# MIDIMaze Server

This is a work in progress server to enable easier MIDIMaze connections. Currently (2026-01-23), this requires custom built firmware from the `netstream` branch of @mozzwald `fujinet-platformio` personal repo (https://github.com/mozzwald/fujinet-firmware/tree/netstream). 

## Objective

The intent of the server is to allow connections from clients without the need for the client to open a port on their firewall. Clients send packets to the server and the server routes them in a ring (A sends to B, B sends to C, C sends to A). The server will wait until all clients are connected before routing any packets.

## Building

Build it with `make` which will produce `mmsrv`. Only tested on Linux.

## Usage

```
Usage: ./mmsrv <port> <number of clients> [--tcp|--udp] [--seq|--no-seq] [--timeout|--no-timeout|--timeout-ms <ms>] [-v|--verbose]
Defaults: --tcp --no-seq --no-timeout
```

 * Recommended transport is TCP (default) but you can select UDP if you reaaallly want.
 * Packet sequencing should not be used with TCP as it adds unecessary extra bytes. For UDP this allows packets to be reordered if they come in out of order.
 * Enabling timeout will "fix" the network ring if a client disconnects. This does not work for midimaze and still causes the game to timeout. Don't use it.
 * The server will display stats every 15 seconds. Adding verbose gives you every packet in or out for debugging. Not recommended for use unless you are actually debugging something.