#include <stdio.h>

struct packet { int length; };

#ifdef WITH_IPV6
int family(void) { return 6; }
#else
int family(void) { return 4; }
#endif

#ifdef _WIN32
int last_error(void) { return WSAGetLastError(); }
#endif

void send_packet(struct packet* p)
{
#ifdef WITH_TRACE
    printf("sending %d bytes\n", p->size);
#endif
    (void)p;
}
