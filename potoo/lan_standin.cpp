// The room's network in tests: a hub that passes everything on, reached by POTOO_HUB, either a port of
// lan_pairs.py, which delays what it passes on, or the path of a socket Potoo listens on.

#include <arpa/inet.h>
#include <cstdlib>
#include <cstring>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "potoo/lan_engine.h"
#include "potoo/lan_socket.h"

namespace {

int Reach(const char *hub) {
	if (hub[0] == '/') {
		sockaddr_un address{};
		address.sun_family = AF_UNIX;
		strncpy(address.sun_path, hub, sizeof(address.sun_path) - 1);
		const int made = socket(AF_UNIX, SOCK_STREAM, 0);
		if (connect(made, (sockaddr *)&address, sizeof(address)) != 0) {
			close(made);
			return -1;
		}
		return made;
	}
	sockaddr_in address{};
	address.sin_family = AF_INET;
	address.sin_port = htons(atoi(hub));
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	const int made = socket(AF_INET, SOCK_STREAM, 0);
	const char *number = getenv("POTOO_SEAT");
	if (!number || connect(made, (sockaddr *)&address, sizeof(address)) != 0) {
		close(made);
		return -1;
	}
	const int on = 1;
	setsockopt(made, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
	const uint32_t seat = atoi(number);
	send(made, &seat, sizeof(seat), MSG_NOSIGNAL);
	return made;
}

struct Standin {
	Standin() {
		const char *hub = getenv("POTOO_HUB");
		if (!hub) {
			return;
		}
		const int made = Reach(hub);
		if (made < 0) {
			abort();
		}
		const PotooLan lan = PotooLanOverSocket(made);
		PotooLanStart(&lan);
		PotooLanListen({PotooLanDatagram, PotooLanAccept, PotooLanReceive, PotooLanClosed, PotooLanStop});
	}
} g_standin;

}  // namespace
