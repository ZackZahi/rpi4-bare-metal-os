// net.c - Show the state of the network

#include "user.h"

static void print_ip(unsigned int ip) {
    printf("%u.%u.%u.%u", ip >> 24, ip >> 16 & 255, ip >> 8 & 255, ip & 255);
}

int main(void) {
    network_info_t info;
    int error = network_info(&info);
    if (error) {
        print_error("net: %s\n", error_text(error));
        return 1;
    }
    if (!info.adapter) {
        printf("There is no network adapter.\n");
        return 0;
    }
    static const char digits[] = "0123456789abcdef";
    char mac[18];
    for (int i = 0; i < 6; i++) {
        mac[i * 3] = digits[info.mac[i] >> 4];
        mac[i * 3 + 1] = digits[info.mac[i] & 15];
        mac[i * 3 + 2] = i < 5 ? ':' : '\0';
    }
    printf("Adapter       %s%s\n", mac, info.link ? "" : ", no cable");
    printf("Received      %lu frames, %lu bytes\n", info.received, info.received_bytes);
    printf("Sent          %lu frames, %lu bytes\n", info.sent, info.sent_bytes);
    if (info.errors) printf("Errors        %lu\n", info.errors);

    if (!info.ip) {
        printf("No address yet\n");
        return 0;
    }
    printf("Address       ");
    print_ip(info.ip);
    printf("\nNetwork mask  ");
    print_ip(info.mask);
    if (info.router) {
        printf("\nRouter        ");
        print_ip(info.router);
    }
    for (int i = 0; i < NAME_SERVERS; i++) {
        if (!info.name_server[i]) continue;
        printf("\nName server   ");
        print_ip(info.name_server[i]);
    }
    printf("\n");
    return 0;
}
