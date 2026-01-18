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
#define SUMMARY_INTERVAL_MS 5000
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
    int bytes_per_line = 16;
    for (int j = 0; j < buff_size; j += bytes_per_line)
    {
        for (int k = 0; (k + j) < buff_size && k < bytes_per_line; k++)
            printf("%02X ", buff[k + j]);
    }
}

int main(int argc, char *argv[])
{
    int port = 0;
    int numclients = 0;
    bool verbose = false;

    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--verbose") == 0)
        {
            verbose = true;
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
            fprintf(stderr, "Usage: %s <port> <number of clients> [-v|--verbose]\n", argv[0]);
            return 1;
        }
    }

    if (port == 0 || numclients == 0)
    {
        fprintf(stderr, "Usage: %s <port> <number of clients> [-v|--verbose]\n", argv[0]);
        return 1;
    }

    int sockfd;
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

    printf("Ready for TCP connections on port %d (%d client slots).\n", port, numclients);

    struct Client *clients = calloc(numclients, sizeof(struct Client));
    if (!clients)
    {
        perror("Failed to allocate memory for clients");
        return 1;
    }
    for (int i = 0; i < numclients; i++)
        clients[i].client_fd = -1;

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
            printf("Client %d registered.\n", nclients+1);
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

    printf("All clients registered.\n");

    // Loop to forward messages
    uint64_t total_received = 0;
    uint64_t total_forwarded = 0;
    uint64_t reorder_count = 0;
    uint64_t duplicate_count = 0;
    uint64_t last_summary_ms = get_time_ms();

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
            expire_clients(clients, numclients, now_ms, CLIENT_TIMEOUT_MS);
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

            if (recv_ret < 2)
                continue;

            uint16_t seq_num = ((uint8_t)buf[0] << 8) | (uint8_t)buf[1];  // Network byte order.

            // We still track reorder/duplicate stats, but never drop old packets.
            if (seq_num == c->last_packet_seq)
                duplicate_count++;
            else if (seq_num < c->last_packet_seq)
                reorder_count++;
            else
                c->last_packet_seq = seq_num;

            expire_clients(clients, numclients, now_ms, CLIENT_TIMEOUT_MS);

            // Forward to the next active client, splicing around inactive peers.
            int next_idx = find_next_active_client(clients, numclients, c->client_num);
            if (next_idx < 0)
                continue;

            const char *payload = buf + sizeof(uint16_t);
            size_t payload_len = (size_t)recv_ret - sizeof(uint16_t);

            if (verbose)
            {
                printf("Packet #%u from address %s:%d to %s:%d\n", seq_num, inet_ntoa(c->client_addr.sin_addr),
                    ntohs(c->client_addr.sin_port), inet_ntoa(clients[next_idx].client_addr.sin_addr),
                    ntohs(clients[next_idx].client_addr.sin_port));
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

    return 0;
}
