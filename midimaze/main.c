#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <inttypes.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <poll.h>
#include <time.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define BUF_SIZE 1024
#define SUMMARY_INTERVAL_MS 15000
#define CLIENT_TIMEOUT_MS 10000
#define POLL_INTERVAL_MS 100

struct Client
{
    uint16_t client_num;
    struct sockaddr_in client_addr;
    int client_fd;
    uint16_t last_packet_seq;
    uint64_t last_seen_ms;
    bool active;
};

struct Client* find_client_by_address(struct Client clients[], int num_clients, const struct sockaddr_in* addr)
{
    for (int i = 0; i < num_clients; i++)
    {
        if (addr->sin_family == clients[i].client_addr.sin_family &&
            addr->sin_port == clients[i].client_addr.sin_port &&
            addr->sin_addr.s_addr == clients[i].client_addr.sin_addr.s_addr)
        {
            return &clients[i];
        }
    }
    printf("Could not find client with address %s:%d\n", inet_ntoa(addr->sin_addr), ntohs(addr->sin_port));
    return NULL;
}

struct Client* find_client_by_fd(struct Client clients[], int num_clients, int fd)
{
    for (int i = 0; i < num_clients; i++)
    {
        if (clients[i].client_fd == fd)
            return &clients[i];
    }
    printf("Could not find client with fd %d\n", fd);
    return NULL;
}

static uint64_t get_time_ms(void)
{
#ifdef CLOCK_MONOTONIC
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
        return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
#endif
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000u + (uint64_t)tv.tv_usec / 1000u;
}

static void format_wall_time(char *buf, size_t len)
{
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    strftime(buf, len, "%Y-%m-%d %H:%M:%S", &tm_now);
}

static void expire_clients(struct Client clients[], int num_clients, uint64_t now_ms, uint64_t timeout_ms)
{
    for (int i = 0; i < num_clients; i++)
    {
        if (clients[i].active && now_ms - clients[i].last_seen_ms > timeout_ms)
            clients[i].active = false;
    }
}

static int count_active_clients(const struct Client clients[], int num_clients)
{
    int active = 0;
    for (int i = 0; i < num_clients; i++)
    {
        if (clients[i].active)
            active++;
    }
    return active;
}

static int find_next_active_client(const struct Client clients[], int num_clients, int start_index)
{
    if (num_clients <= 1)
        return -1;

    for (int offset = 1; offset < num_clients; offset++)
    {
        int idx = (start_index + offset) % num_clients;
        if (clients[idx].active)
            return idx;
    }
    return -1;
}

static int find_inactive_slot(const struct Client clients[], int num_clients)
{
    for (int i = 0; i < num_clients; i++)
    {
        if (!clients[i].active)
            return i;
    }
    return -1;
}

void util_dump_bytes(const uint8_t *buff, uint32_t buff_size)
{
    uint32_t bytes_per_line = 16;
    for (uint32_t j = 0; j < buff_size; j += bytes_per_line)
    {
        for (uint32_t k = 0; (k + j) < buff_size && k < bytes_per_line; k++)
            printf("%02X ", buff[k + j]);
    }
}

int main(int argc, char *argv[])
{
    int port = 0;
    int numclients = 0;
    bool verbose = false;
    bool use_tcp = true;
    bool use_seq = false;
    bool use_timeout = false;
    uint64_t timeout_ms = CLIENT_TIMEOUT_MS;

    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--verbose") == 0)
        {
            verbose = true;
        }
        else if (strcmp(argv[i], "-t") == 0 || strcmp(argv[i], "--tcp") == 0)
        {
            use_tcp = true;
        }
        else if (strcmp(argv[i], "-u") == 0 || strcmp(argv[i], "--udp") == 0)
        {
            use_tcp = false;
        }
        else if (strcmp(argv[i], "--no-seq") == 0)
        {
            use_seq = false;
        }
        else if (strcmp(argv[i], "--seq") == 0)
        {
            use_seq = true;
        }
        else if (strcmp(argv[i], "--timeout") == 0)
        {
            use_timeout = true;
        }
        else if (strcmp(argv[i], "--no-timeout") == 0)
        {
            use_timeout = false;
        }
        else if (strcmp(argv[i], "--timeout-ms") == 0)
        {
            if (i + 1 >= argc)
            {
                fprintf(stderr, "Missing value for --timeout-ms\n");
                return 1;
            }
            timeout_ms = (uint64_t)strtoull(argv[++i], NULL, 10);
            use_timeout = true;
        }
        else if (port == 0)
        {
            port = atoi(argv[i]);
        }
        else if (numclients == 0)
        {
            numclients = atoi(argv[i]);
        }
        else
        {
            fprintf(stderr, "Usage: %s <port> <number of clients> [--tcp|--udp] [--seq|--no-seq] [--timeout|--no-timeout|--timeout-ms <ms>] [-v|--verbose]\n"
                            "Defaults: --tcp --no-seq --no-timeout\n", argv[0]);
            return 1;
        }
    }

    if (port == 0 || numclients == 0)
    {
        fprintf(stderr, "Usage: %s <port> <number of clients> [--tcp|--udp] [--seq|--no-seq] [--timeout|--no-timeout|--timeout-ms <ms>] [-v|--verbose]\n"
                        "Defaults: --tcp --no-seq --no-timeout\n", argv[0]);
        return 1;
    }

    int sockfd;
    if (use_tcp)
    {
        if ((sockfd = socket(AF_INET, SOCK_STREAM, 0)) < 0)
        {
            perror("socket creation failed");
            return 1;
        }

        {
            int rcvbuf = 1024 * 1024;
            if (setsockopt(sockfd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf)) < 0)
                perror("warning: failed to set SO_RCVBUF");
        }

        struct sockaddr_in servaddr;
        memset(&servaddr, 0, sizeof(servaddr));

        servaddr.sin_family = AF_INET;
        servaddr.sin_addr.s_addr = htonl(INADDR_ANY);
        servaddr.sin_port = htons(port);

        if (bind(sockfd, (struct sockaddr*)&servaddr, sizeof(servaddr)) < 0)
        {
            perror("bind failed");
            return 1;
        }

        if (listen(sockfd, numclients) < 0)
        {
            perror("listen failed");
            return 1;
        }

        printf("Ready for %s connections on port %d (%d client slots, sequencing %s, timeout %s).\n",
            use_tcp ? "TCP" : "UDP", port, numclients, use_seq ? "on" : "off", use_timeout ? "on" : "off");

        struct Client *clients = calloc(numclients, sizeof(struct Client));
        if (!clients)
        {
            perror("Failed to allocate memory for clients");
            return 1;
        }
        for (int i = 0; i < numclients; i++)
        {
            clients[i].client_fd = -1;
            clients[i].active = false;
        }

        int nclients = 0;
        while (nclients < numclients)
        {
            char buf[BUF_SIZE];
            memset(buf, 0, BUF_SIZE);

            struct sockaddr_in cliaddr;
            socklen_t clilen = sizeof(cliaddr);

            int client_fd = accept(sockfd, (struct sockaddr*)&cliaddr, &clilen);
            if (client_fd < 0)
            {
                perror("accept failed");
                continue;
            }

            ssize_t recv_ret = recv(client_fd, buf, BUF_SIZE, 0);
            if (recv_ret < 0)
            {
                perror("recv failed");
                close(client_fd);
                continue;
            }
            if (recv_ret == 0)
            {
                close(client_fd);
                continue;
            }

            if (strncmp(buf, "REGISTER", 8) == 0)
            {
                // Add the client to the clients array
                printf("Client %d registered.\n", nclients + 1);
                clients[nclients].client_num = nclients;
                clients[nclients].client_addr = cliaddr;
                clients[nclients].client_fd = client_fd;
                clients[nclients].last_packet_seq = 0;
                clients[nclients].last_seen_ms = get_time_ms();
                clients[nclients].active = true;
                nclients++;
            }
            else
            {
                printf("Unknown message received: %s\n", buf);
                close(client_fd);
            }
        }

        char ts[32];
        format_wall_time(ts, sizeof(ts));
        printf("%s All clients registered.\n", ts);

        // Loop to forward messages
        uint64_t total_received = 0;
        uint64_t total_forwarded = 0;
        uint64_t reorder_count = 0;
        uint64_t duplicate_count = 0;
        uint64_t last_summary_ms = get_time_ms();
        uint64_t last_data_ms = last_summary_ms;
        bool data_stopped_reported = false;

        int listen_fd = sockfd;
        while (1)
        {
            char buf[BUF_SIZE];
            memset(buf, 0, BUF_SIZE);

            struct pollfd pfds[numclients + 1];
            int idx_map[numclients + 1];
            int pcount = 0;
            pfds[pcount].fd = listen_fd;
            pfds[pcount].events = POLLIN;
            pfds[pcount].revents = 0;
            idx_map[pcount] = -1;
            pcount++;
            for (int i = 0; i < numclients; i++)
            {
                if (clients[i].client_fd >= 0)
                {
                    pfds[pcount].fd = clients[i].client_fd;
                    pfds[pcount].events = POLLIN;
                    pfds[pcount].revents = 0;
                    idx_map[pcount] = i;
                    pcount++;
                }
            }

            int poll_ret = poll(pfds, pcount, POLL_INTERVAL_MS);
            uint64_t now_ms = get_time_ms();
            if (poll_ret < 0)
            {
                perror("poll failed");
                continue;
            }
            else if (poll_ret == 0)
            {
                if (!data_stopped_reported && now_ms - last_data_ms >= 30000)
                {
                    char ts[32];
                    format_wall_time(ts, sizeof(ts));
                    printf("%s data stream stopped.\n", ts);
                    data_stopped_reported = true;
                }
                if (use_timeout)
                    expire_clients(clients, numclients, now_ms, timeout_ms);
                if (now_ms - last_summary_ms >= SUMMARY_INTERVAL_MS)
                {
                    printf("Summary: active=%d received=%" PRIu64 " forwarded=%" PRIu64 " reorders=%" PRIu64 " duplicates=%" PRIu64 "\n",
                        count_active_clients(clients, numclients), total_received, total_forwarded, reorder_count, duplicate_count);
                    last_summary_ms = now_ms;
                }
                continue;
            }

            for (int i = 0; i < pcount; i++)
            {
                if ((pfds[i].revents & POLLIN) == 0)
                    continue;

                if (idx_map[i] == -1)
                {
                    struct sockaddr_in cliaddr;
                    socklen_t clilen = sizeof(cliaddr);
                    int client_fd = accept(listen_fd, (struct sockaddr*)&cliaddr, &clilen);
                    if (client_fd < 0)
                    {
                        perror("accept failed");
                        continue;
                    }

                    ssize_t recv_ret = recv(client_fd, buf, BUF_SIZE, 0);
                    if (recv_ret < 0)
                    {
                        perror("recv failed");
                        close(client_fd);
                        continue;
                    }
                    if (recv_ret == 0)
                    {
                        close(client_fd);
                        continue;
                    }

                    if (recv_ret >= 8 && strncmp(buf, "REGISTER", 8) == 0)
                    {
                        int slot = find_inactive_slot(clients, numclients);
                        if (slot < 0)
                        {
                            close(client_fd);
                            continue;
                        }
                        printf("Client %d re-registered.\n", slot + 1);
                        clients[slot].client_addr = cliaddr;
                        clients[slot].client_fd = client_fd;
                        clients[slot].last_packet_seq = 0;
                        clients[slot].last_seen_ms = now_ms;
                        clients[slot].active = true;
                    }
                    else
                    {
                        printf("Unknown message received: %s\n", buf);
                        close(client_fd);
                    }
                    continue;
                }

                ssize_t recv_ret = recv(pfds[i].fd, buf, BUF_SIZE, 0);
                if (recv_ret < 0)
                {
                    perror("recv failed");
                    continue;
                }
                if (recv_ret == 0)
                {
                    int idx = idx_map[i];
                    close(clients[idx].client_fd);
                    clients[idx].client_fd = -1;
                    clients[idx].active = false;
                    continue;
                }
                total_received++;

                int idx = idx_map[i];
                struct Client* c = &clients[idx];

                // Track liveness per client to allow splicing around inactive peers.
                c->last_seen_ms = now_ms;
                c->active = true;

                if (recv_ret >= 8 && strncmp(buf, "REGISTER", 8) == 0)
                    continue;

                last_data_ms = now_ms;
                data_stopped_reported = false;

                uint16_t seq_num = 0;
                const char *payload = buf;
                size_t payload_len = (size_t)recv_ret;

                if (use_seq)
                {
                    if (recv_ret < 2)
                        continue;
                    seq_num = ((uint8_t)buf[0] << 8) | (uint8_t)buf[1];  // Network byte order.

                    // We still track reorder/duplicate stats, but never drop old packets.
                    if (seq_num == c->last_packet_seq)
                        duplicate_count++;
                    else if (seq_num < c->last_packet_seq)
                        reorder_count++;
                    else
                        c->last_packet_seq = seq_num;

                    payload = buf + sizeof(uint16_t);
                    payload_len = (size_t)recv_ret - sizeof(uint16_t);
                }

                if (use_timeout)
                    expire_clients(clients, numclients, now_ms, timeout_ms);

                // Forward to the next active client, splicing around inactive peers.
                int next_idx = find_next_active_client(clients, numclients, c->client_num);
                if (next_idx < 0)
                    continue;

                if (verbose)
                {
                    if (use_seq)
                    {
                        printf("Packet #%u from address %s:%d to %s:%d\n", seq_num, inet_ntoa(c->client_addr.sin_addr),
                            ntohs(c->client_addr.sin_port), inet_ntoa(clients[next_idx].client_addr.sin_addr),
                            ntohs(clients[next_idx].client_addr.sin_port));
                    }
                    else
                    {
                        printf("Packet from address %s:%d to %s:%d\n", inet_ntoa(c->client_addr.sin_addr),
                            ntohs(c->client_addr.sin_port), inet_ntoa(clients[next_idx].client_addr.sin_addr),
                            ntohs(clients[next_idx].client_addr.sin_port));
                    }
                }

                ssize_t send_ret = send(clients[next_idx].client_fd, payload, payload_len, 0);
                if (send_ret < 0)
                {
                    perror("send failed");
                    continue;
                }
                total_forwarded++;

                if (verbose)
                {
                    printf("PKT: ");
                    util_dump_bytes((const uint8_t *)payload, (uint32_t)payload_len);
                    printf("\n");
                }
            }

            if (now_ms - last_summary_ms >= SUMMARY_INTERVAL_MS)
            {
                printf("Summary: active=%d received=%" PRIu64 " forwarded=%" PRIu64 " reorders=%" PRIu64 " duplicates=%" PRIu64 "\n",
                    count_active_clients(clients, numclients), total_received, total_forwarded, reorder_count, duplicate_count);
                last_summary_ms = now_ms;
            }
        }
    }
    else
    {
        if ((sockfd = socket(AF_INET, SOCK_DGRAM, 0)) < 0)
        {
            perror("socket creation failed");
            return 1;
        }

        {
            int rcvbuf = 1024 * 1024;
            if (setsockopt(sockfd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf)) < 0)
                perror("warning: failed to set SO_RCVBUF");
        }

        struct sockaddr_in servaddr;
        memset(&servaddr, 0, sizeof(servaddr));

        servaddr.sin_family = AF_INET;
        servaddr.sin_addr.s_addr = htonl(INADDR_ANY);
        servaddr.sin_port = htons(port);

        if (bind(sockfd, (struct sockaddr*)&servaddr, sizeof(servaddr)) < 0)
        {
            perror("bind failed");
            return 1;
        }

        printf("Ready for %s packets on port %d (%d client slots, sequencing %s, timeout %s).\n",
            use_tcp ? "TCP" : "UDP", port, numclients, use_seq ? "on" : "off", use_timeout ? "on" : "off");

        struct Client *clients = calloc(numclients, sizeof(struct Client));
        if (!clients)
        {
            perror("Failed to allocate memory for clients");
            return 1;
        }
        for (int i = 0; i < numclients; i++)
        {
            clients[i].client_fd = -1;
            clients[i].active = false;
        }

        int nclients = 0;
        while (nclients < numclients)
        {
            char buf[BUF_SIZE];
            memset(buf, 0, BUF_SIZE);

            struct sockaddr_in cliaddr;
            socklen_t clilen = sizeof(cliaddr);

            ssize_t recvfrom_ret = recvfrom(sockfd, buf, BUF_SIZE, 0, (struct sockaddr*)&cliaddr, &clilen);
            if (recvfrom_ret < 0)
            {
                perror("recvfrom failed");
                continue;
            }

            if (strncmp(buf, "REGISTER", 8) == 0)
            {
                // Add the client to the clients array
                printf("Client %d registered.\n", nclients + 1);
                clients[nclients].client_num = nclients;
                clients[nclients].client_addr = cliaddr;
                clients[nclients].last_packet_seq = 0;
                clients[nclients].last_seen_ms = get_time_ms();
                clients[nclients].active = true;
                nclients++;
            }
            else
            {
                printf("Unknown message received: %s\n", buf);
            }
        }

        char ts[32];
        format_wall_time(ts, sizeof(ts));
        printf("%s All clients registered.\n", ts);

        // Loop to forward messages
        uint64_t total_received = 0;
        uint64_t total_forwarded = 0;
        uint64_t reorder_count = 0;
        uint64_t duplicate_count = 0;
        uint64_t last_summary_ms = get_time_ms();
        uint64_t last_data_ms = last_summary_ms;
        bool data_stopped_reported = false;

        struct pollfd pfd;
        pfd.fd = sockfd;
        pfd.events = POLLIN;
        pfd.revents = 0;

        while (1)
        {
            char buf[BUF_SIZE];
            memset(buf, 0, BUF_SIZE);

            struct sockaddr_in cliaddr;
            socklen_t clilen = sizeof(cliaddr);

            int poll_ret = poll(&pfd, 1, POLL_INTERVAL_MS);
            uint64_t now_ms = get_time_ms();
            if (poll_ret < 0)
            {
                perror("poll failed");
                continue;
            }
            else if (poll_ret == 0)
            {
                if (!data_stopped_reported && now_ms - last_data_ms >= 30000)
                {
                    char ts[32];
                    format_wall_time(ts, sizeof(ts));
                    printf("%s data stream stopped.\n", ts);
                    data_stopped_reported = true;
                }
                if (use_timeout)
                    expire_clients(clients, numclients, now_ms, timeout_ms);
                if (now_ms - last_summary_ms >= SUMMARY_INTERVAL_MS)
                {
                    printf("Summary: active=%d received=%" PRIu64 " forwarded=%" PRIu64 " reorders=%" PRIu64 " duplicates=%" PRIu64 "\n",
                        count_active_clients(clients, numclients), total_received, total_forwarded, reorder_count, duplicate_count);
                    last_summary_ms = now_ms;
                }
                continue;
            }
            if ((pfd.revents & POLLIN) == 0)
                continue;

            ssize_t recvfrom_ret = recvfrom(sockfd, buf, BUF_SIZE, 0, (struct sockaddr*)&cliaddr, &clilen);
            if (recvfrom_ret < 0)
            {
                perror("recvfrom failed");
                continue;
            }
            total_received++;

            struct Client* c = find_client_by_address(clients, numclients, &cliaddr); // Get the active client
            if (c == NULL)
            {
                perror("find_client_by_address null");
                continue;
            }

            // Track liveness per client to allow splicing around inactive peers.
            c->last_seen_ms = now_ms;
            c->active = true;

            if (recvfrom_ret >= 8 && strncmp(buf, "REGISTER", 8) == 0)
                continue;

            last_data_ms = now_ms;
            data_stopped_reported = false;

            uint16_t seq_num = 0;
            const char *payload = buf;
            size_t payload_len = (size_t)recvfrom_ret;

            if (use_seq)
            {
                if (recvfrom_ret < 2)
                    continue;
                seq_num = ((uint8_t)buf[0] << 8) | (uint8_t)buf[1];  // Network byte order.

                // We still track reorder/duplicate stats, but never drop old packets.
                if (seq_num == c->last_packet_seq)
                    duplicate_count++;
                else if (seq_num < c->last_packet_seq)
                    reorder_count++;
                else
                    c->last_packet_seq = seq_num;

                payload = buf + sizeof(uint16_t);
                payload_len = (size_t)recvfrom_ret - sizeof(uint16_t);
            }

            if (use_timeout)
                expire_clients(clients, numclients, now_ms, timeout_ms);

            // Forward to the next active client, splicing around inactive peers.
            int next_idx = find_next_active_client(clients, numclients, c->client_num);
            if (next_idx < 0)
                continue;

            if (verbose)
            {
                if (use_seq)
                {
                    printf("Packet #%u from address %s:%d to %s:%d\n", seq_num, inet_ntoa(cliaddr.sin_addr),
                        ntohs(cliaddr.sin_port), inet_ntoa(clients[next_idx].client_addr.sin_addr),
                        ntohs(clients[next_idx].client_addr.sin_port));
                }
                else
                {
                    printf("Packet from address %s:%d to %s:%d\n", inet_ntoa(cliaddr.sin_addr),
                        ntohs(cliaddr.sin_port), inet_ntoa(clients[next_idx].client_addr.sin_addr),
                        ntohs(clients[next_idx].client_addr.sin_port));
                }
            }

            socklen_t addrlen = sizeof(clients[next_idx].client_addr);
            ssize_t sendto_ret = sendto(sockfd, payload, payload_len, 0,
                (struct sockaddr*)&(clients[next_idx].client_addr), addrlen);

            if (sendto_ret < 0)
            {
                perror("sendto failed");
                continue;
            }
            total_forwarded++;

            if (verbose)
            {
                printf("PKT: ");
                util_dump_bytes((const uint8_t *)payload, (uint32_t)payload_len);
                printf("\n");
            }

            if (now_ms - last_summary_ms >= SUMMARY_INTERVAL_MS)
            {
                printf("Summary: active=%d received=%" PRIu64 " forwarded=%" PRIu64 " reorders=%" PRIu64 " duplicates=%" PRIu64 "\n",
                    count_active_clients(clients, numclients), total_received, total_forwarded, reorder_count, duplicate_count);
                last_summary_ms = now_ms;
            }
        }
    }

    return 0;
}
