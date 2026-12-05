// netprobe: tries to connect to 127.0.0.1:<port>, and says what happened: "connected", or the
// error. Bundled into test copies of the app alone, signed as the import helpers are, and spawned
// by the app's --network-probe, it runs in the sandbox the helpers inherit, to show that sandbox
// keeps them offline (ADR 0020, decision 11; Launcher/test/app.test.mjs).
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(int argc, char** argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: netprobe <port>\n");
        return 2;
    }
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        printf("%s\n", strerror(errno));
        return 0;
    }
    struct sockaddr_in address;
    memset(&address, 0, sizeof address);
    address.sin_len = sizeof address;
    address.sin_family = AF_INET;
    address.sin_port = htons((unsigned short)atoi(argv[1]));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (const struct sockaddr*)&address, sizeof address) == 0) {
        printf("connected\n");
    } else {
        printf("%s\n", strerror(errno));
    }
    close(fd);
    return 0;
}
