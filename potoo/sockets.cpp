// The engine has no network but the room's (lan.cpp). These stand in for the system's calls inside this
// library, so nothing in PPSSPP can open a socket or look up a name, whatever a setting or a game asks.

#include <arpa/inet.h>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <netdb.h>
#include <sys/socket.h>

extern "C" {

int socket(int, int, int) {
	errno = ENETDOWN;
	return -1;
}

// Only addresses already written as numbers.
int getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **result) {
	struct Entry {
		addrinfo info;
		sockaddr_in address;
	};
	in_addr number;
	*result = nullptr;
	if (!node || inet_pton(AF_INET, node, &number) != 1) {
		return EAI_NONAME;
	}
	Entry *entry = (Entry *)calloc(1, sizeof(Entry));
	if (!entry) {
		return EAI_MEMORY;
	}
	entry->address.sin_family = AF_INET;
	entry->address.sin_addr = number;
	entry->address.sin_port = htons((uint16_t)(service ? atoi(service) : 0));
	entry->info.ai_family = AF_INET;
	entry->info.ai_socktype = hints ? hints->ai_socktype : 0;
	entry->info.ai_protocol = hints ? hints->ai_protocol : 0;
	entry->info.ai_addrlen = sizeof(entry->address);
	entry->info.ai_addr = (sockaddr *)&entry->address;
	*result = &entry->info;
	return 0;
}

void freeaddrinfo(struct addrinfo *result) {
	free(result);
}

struct hostent *gethostbyname(const char *) {
	return nullptr;
}

}
