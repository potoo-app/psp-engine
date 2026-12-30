#include "potoo/lan_socket.h"

#include <cerrno>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

enum Kind : uint32_t { DATAGRAM = 1, OPEN = 2, DATA = 3, CLOSE = 4, ANSWER = 5 };

struct Header {
	uint32_t length;
	uint32_t kind;
	uint32_t stream;
	uint32_t address;
	uint32_t fromPort;
	uint32_t toPort;
};

constexpr uint32_t kLongest = 1 << 20;

// Datagrams a slow reader hasn't taken are lost past this, and past the other the reader counts as gone.
constexpr size_t kDatagramQueue = 1 << 20;
constexpr size_t kQueue = 16 << 20;

typedef std::vector<uint8_t> Bytes;

struct Link {
	int socket;
	std::mutex lock;
	std::condition_variable changed;
	std::deque<Bytes> outgoing;
	size_t bytes = 0;
	bool over = false;
	std::thread writer, reader;
};

// Stays for as long as the process does, as the engine may still send after PotooLanLeave.
Link *g_link;

// Never waits for the reader.
void Send(Kind kind, uint32_t stream, uint32_t address, uint16_t fromPort, uint16_t toPort, const void *data, int32_t length) {
	if (length < 0 || (length && !data)) {
		return;
	}
	const Header header{(uint32_t)length, kind, stream, address, fromPort, toPort};
	Bytes message(sizeof(header) + length);
	memcpy(message.data(), &header, sizeof(header));
	if (length) {
		memcpy(&message[sizeof(header)], data, length);
	}
	std::lock_guard<std::mutex> guard(g_link->lock);
	if (g_link->over || (kind == DATAGRAM && g_link->bytes > kDatagramQueue)) {
		return;
	}
	if (g_link->bytes > kQueue) {
		g_link->over = true;
		shutdown(g_link->socket, SHUT_RDWR);
	} else {
		g_link->bytes += message.size();
		g_link->outgoing.push_back(std::move(message));
	}
	g_link->changed.notify_one();
}

bool Write(const Bytes &message) {
	for (size_t at = 0; at < message.size();) {
#ifdef MSG_NOSIGNAL
		const ssize_t sent = send(g_link->socket, &message[at], message.size() - at, MSG_NOSIGNAL);
#else
		const ssize_t sent = send(g_link->socket, &message[at], message.size() - at, 0);
#endif
		if (sent < 0 && errno == EINTR) {
			continue;
		}
		if (sent <= 0) {
			return false;
		}
		at += sent;
	}
	return true;
}

void WriteAll() {
	std::unique_lock<std::mutex> guard(g_link->lock);
	while (true) {
		g_link->changed.wait(guard, [] { return g_link->over || !g_link->outgoing.empty(); });
		if (g_link->over) {
			return;
		}
		const Bytes message = std::move(g_link->outgoing.front());
		g_link->outgoing.pop_front();
		g_link->bytes -= message.size();
		guard.unlock();
		const bool sent = Write(message);
		guard.lock();
		if (!sent) {
			// Half a message may be out, so nothing after it could be read.
			g_link->over = true;
			shutdown(g_link->socket, SHUT_RDWR);
		}
	}
}

bool Read(void *data, size_t length) {
	for (size_t at = 0; at < length;) {
		const ssize_t got = recv(g_link->socket, (uint8_t *)data + at, length - at, 0);
		if (got < 0 && errno == EINTR) {
			continue;
		}
		if (got <= 0) {
			return false;
		}
		at += got;
	}
	return true;
}

void Listen(PotooLanEngine engine) {
	Header header;
	std::vector<uint8_t> data;
	while (Read(&header, sizeof(header)) && header.length <= kLongest) {
		data.resize(header.length);
		if (!Read(data.data(), data.size())) {
			break;
		}
		switch (header.kind) {
		case DATAGRAM:
			engine.datagram(header.address, header.fromPort, header.toPort, data.data(), header.length);
			break;
		case OPEN:
			Send(ANSWER, engine.accept(header.address, header.fromPort, header.toPort), header.stream, 0, 0, nullptr, 0);
			break;
		case DATA:
			if (!engine.receive(header.stream, data.data(), header.length)) {
				Send(CLOSE, header.stream, 0, 0, 0, nullptr, 0);
			}
			break;
		case CLOSE:
			engine.closed(header.stream);
			break;
		}
	}
	engine.stop();
}

}  // namespace

PotooLan PotooLanOverSocket(int socket) {
	const int room = 1 << 20;
	setsockopt(socket, SOL_SOCKET, SO_SNDBUF, &room, sizeof(room));
#ifdef SO_NOSIGPIPE
	const int on = 1;
	setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
	g_link = new Link();
	g_link->socket = socket;
	g_link->writer = std::thread(WriteAll);
	return PotooLan{
		nullptr,
		[](void *, uint16_t fromPort, uint32_t to, uint16_t toPort, const void *data, int32_t length) { Send(DATAGRAM, 0, to, fromPort, toPort, data, length); },
		[](void *, uint32_t stream, uint16_t fromPort, uint32_t to, uint16_t toPort) { Send(OPEN, stream, to, fromPort, toPort, nullptr, 0); },
		[](void *, uint32_t stream, const void *data, int32_t length) { Send(DATA, stream, 0, 0, 0, data, length); },
		[](void *, uint32_t stream) { Send(CLOSE, stream, 0, 0, 0, nullptr, 0); },
	};
}

void PotooLanListen(const PotooLanEngine &engine) {
	g_link->reader = std::thread(Listen, engine);
}

void PotooLanLeave() {
	if (!g_link) {
		return;
	}
	{
		std::lock_guard<std::mutex> guard(g_link->lock);
		g_link->over = true;
		shutdown(g_link->socket, SHUT_RDWR);
	}
	g_link->changed.notify_one();
	for (std::thread *thread : {&g_link->writer, &g_link->reader}) {
		if (thread->joinable()) {
			thread->join();
		}
	}
	close(g_link->socket);
}
