// PPSSPP's relay transport and its ad hoc server client, on a Potoo room's network instead of sockets.
// This stands in for two parts of ext/aemu_postoffice: the relay client (postoffice.c) and the socket
// calls under the ad hoc server client (sock_impl). Defining all of both here keeps the linker from
// taking the originals out of the static library.

#include "potoo/lan_engine.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#ifndef _WIN32
#include <arpa/inet.h>
#endif

#include "Core/HLE/proAdhoc.h"
extern "C" {
#include "ext/aemu_postoffice/client/postoffice_client.h"
#include "ext/aemu_postoffice/client/sock_impl.h"
}

namespace {

typedef std::vector<uint8_t> Bytes;

// What a PTP stream carries: one of these, a length, and for DATA that many bytes.
enum Frame : uint8_t {
	FRAME_ACCEPTED = 1,
	FRAME_DATA = 2,
	FRAME_TAKEN = 3,  // the length is how many bytes the other side has read
};
const size_t FRAME_HEADER = 5;
// The most a side sends ahead of what the other has read.
const size_t PTP_WINDOW = 64 * 1024;
const size_t PDP_QUEUE = 256 * 1024;
const size_t PDP_COUNT = 4096;
// What the ad hoc server may have said that its client hasn't read yet.
const size_t RAW_QUEUE = 256 * 1024;
const size_t WAITING_COUNT = 64;
// Datagrams the host is too slow for are lost past this.
const size_t OUTGOING_QUEUE = 1024 * 1024;
const auto CONNECT_LIMIT = std::chrono::seconds(5);

struct Stream {
	uint32_t id = 0;
	bool raw = false;  // the ad hoc server's, without frames
	bool accepted = false;
	bool closed = false;
	Bytes incoming;  // not yet a whole frame, or the raw bytes
	std::deque<Bytes> blocks;
	size_t blockBytes = 0;
	size_t unread = 0;  // sent and not yet read by the other side
	std::shared_ptr<Stream> self;  // the other end, for a console that connects to itself
	SceNetEtherAddr peer{};
	int peerPort = 0;
};

struct Pdp {
	struct Datagram {
		uint32_t from;
		bool own;
		uint16_t port;
		Bytes data;
	};
	SceNetEtherAddr mac{};
	uint16_t port = 0;
	std::deque<Datagram> datagrams;
	size_t bytes = 0;
};

struct Listener {
	SceNetEtherAddr mac{};
	uint16_t port = 0;
	std::deque<std::shared_ptr<Stream>> waiting;
};

typedef std::shared_ptr<Stream> StreamRef;

// A call to the host that is still to be made.
struct Outgoing {
	enum Kind { DATAGRAM, OPEN, SEND, CLOSE } kind;
	uint32_t stream = 0;
	uint16_t fromPort = 0;
	uint32_t to = 0;
	uint16_t toPort = 0;
	Bytes data;
};

std::mutex g_lock;
std::condition_variable g_changed;
PotooLan g_lan{};
bool g_open;
uint32_t g_nextStream = 1;
std::map<uint32_t, StreamRef> g_streams;
std::vector<Pdp *> g_pdps;
std::vector<Listener *> g_listeners;
std::deque<Outgoing> g_outgoing;
size_t g_outgoingBytes;
bool g_passing;

void Queue(Outgoing outgoing) {
	g_outgoingBytes += outgoing.data.size();
	g_outgoing.push_back(std::move(outgoing));
}

// Makes the queued calls without g_lock, as the host may hold a lock of its own or call right back. One
// thread at a time does it, for all of them, so they keep their order.
void PassOn(std::unique_lock<std::mutex> &guard) {
	if (g_passing) {
		return;
	}
	g_passing = true;
	while (!g_outgoing.empty()) {
		const Outgoing next = std::move(g_outgoing.front());
		g_outgoing.pop_front();
		g_outgoingBytes -= next.data.size();
		const PotooLan lan = g_lan;
		guard.unlock();
		switch (next.kind) {
		case Outgoing::DATAGRAM:
			lan.datagram(lan.context, next.fromPort, next.to, next.toPort, next.data.data(), (int32_t)next.data.size());
			break;
		case Outgoing::OPEN:
			lan.open(lan.context, next.stream, next.fromPort, next.to, next.toPort);
			break;
		case Outgoing::SEND:
			lan.send(lan.context, next.stream, next.data.data(), (int32_t)next.data.size());
			break;
		case Outgoing::CLOSE:
			lan.close(lan.context, next.stream);
			break;
		}
		guard.lock();
	}
	g_passing = false;
}

// Holds g_lock, then passes on what was queued meanwhile.
struct SendingGuard {
	std::unique_lock<std::mutex> lock{g_lock};
	~SendingGuard() { PassOn(lock); }
};

bool SameMac(const SceNetEtherAddr &a, const void *b) {
	return memcmp(a.data, b, sizeof(a.data)) == 0;
}

StreamRef MakeStream() {
	auto stream = std::make_shared<Stream>();
	do {
		// The ad hoc server client keeps it in an int and takes 0 and less for a failure.
		stream->id = g_nextStream;
		g_nextStream = g_nextStream % 0x7FFFFFFF + 1;
	} while (g_streams.count(stream->id));
	g_streams[stream->id] = stream;
	return stream;
}

Bytes MakeFrame(Frame type, uint32_t length, const void *data) {
	Bytes frame(FRAME_HEADER + (data ? length : 0));
	frame[0] = type;
	memcpy(&frame[1], &length, sizeof(length));
	if (data && length) {
		memcpy(&frame[FRAME_HEADER], data, length);
	}
	return frame;
}

void Take(Stream &stream, const void *data, size_t length);

void SendFrame(Stream &stream, Frame type, uint32_t length, const void *data = nullptr) {
	Bytes frame = MakeFrame(type, length, data);
	if (stream.self) {
		Take(*stream.self, frame.data(), frame.size());
	} else if (g_open && !stream.closed) {
		Queue({Outgoing::SEND, stream.id, 0, 0, 0, std::move(frame)});
	}
}

void Take(Stream &stream, const void *data, size_t length) {
	const uint8_t *bytes = (const uint8_t *)data;
	stream.incoming.insert(stream.incoming.end(), bytes, bytes + length);
	if (stream.raw) {
		stream.closed = stream.closed || stream.incoming.size() > RAW_QUEUE;
		return;
	}
	size_t at = 0;
	while (stream.incoming.size() - at >= FRAME_HEADER) {
		uint32_t size;
		memcpy(&size, &stream.incoming[at + 1], sizeof(size));
		const uint8_t type = stream.incoming[at];
		if (type == FRAME_DATA) {
			// A side that sends on without being read isn't keeping to the window.
			if (size > AEMU_POSTOFFICE_PTP_BLOCK_MAX || stream.blockBytes + size > PTP_WINDOW + AEMU_POSTOFFICE_PTP_BLOCK_MAX || stream.blocks.size() >= PTP_WINDOW) {
				stream.closed = true;
				break;
			}
			if (stream.incoming.size() - at - FRAME_HEADER < size) {
				break;
			}
			const auto start = stream.incoming.begin() + at + FRAME_HEADER;
			stream.blocks.emplace_back(start, start + size);
			stream.blockBytes += size;
			at += size;
		} else if (type == FRAME_TAKEN) {
			stream.unread -= std::min<size_t>(stream.unread, size);
		} else if (type == FRAME_ACCEPTED) {
			stream.accepted = true;
		} else {
			stream.closed = true;
			break;
		}
		at += FRAME_HEADER;
	}
	stream.incoming.erase(stream.incoming.begin(), stream.incoming.begin() + at);
}

void Close(const StreamRef &stream) {
	g_streams.erase(stream->id);
	if (stream->self) {
		stream->self->closed = true;
		stream->self->self = nullptr;
		stream->self = nullptr;
	} else if (g_open && !stream->closed) {
		Queue({Outgoing::CLOSE, stream->id});
	}
	stream->closed = true;
	g_changed.notify_all();
}

Listener *FindListener(uint16_t port, const void *mac) {
	for (Listener *listener : g_listeners) {
		if (listener->port == port && (!mac || SameMac(listener->mac, mac))) {
			return listener;
		}
	}
	return nullptr;
}

bool IsLocal(const void *mac) {
	SceNetEtherAddr local;
	getLocalMac(&local);
	return SameMac(local, mac);
}

bool AddressOf(const void *mac, uint32_t *address) {
	SceNetEtherAddr target;
	memcpy(target.data, mac, sizeof(target.data));
	uint32_t ip;
	if (!resolveMAC(&target, &ip, nullptr)) {
		return false;
	}
	*address = ntohl(ip);
	return true;
}

// The console the room says sent something, if it's in the game's group.
bool MacOf(uint32_t address, SceNetEtherAddr *mac) {
	std::lock_guard<std::recursive_mutex> guard(peerlock);
	const SceNetAdhocctlPeerInfo *peer = findFriendByIP(htonl(address));
	if (!peer) {
		return false;
	}
	*mac = peer->mac_addr;
	return true;
}

StreamRef &Ref(void *handle) {
	return *(StreamRef *)handle;
}

StreamRef Find(uint32_t id) {
	auto it = g_streams.find(id);
	return it == g_streams.end() ? nullptr : it->second;
}

}  // namespace

void PotooLanStart(const PotooLan *lan) {
	std::lock_guard<std::mutex> guard(g_lock);
	g_streams.clear();
	g_outgoing.clear();
	g_outgoingBytes = 0;
	g_lan = lan ? *lan : PotooLan{};
	g_open = lan != nullptr;
}

void PotooLanStop() {
	std::lock_guard<std::mutex> guard(g_lock);
	g_open = false;
	g_outgoing.clear();
	g_outgoingBytes = 0;
	for (auto &stream : g_streams) {
		stream.second->closed = true;
	}
	g_changed.notify_all();
}

void PotooLanDatagram(uint32_t from, uint16_t fromPort, uint16_t toPort, const void *data, int32_t length) {
	if (length < 0 || length > AEMU_POSTOFFICE_PDP_BLOCK_MAX || (length && !data)) {
		return;
	}
	std::lock_guard<std::mutex> guard(g_lock);
	for (Pdp *pdp : g_pdps) {
		if (pdp->port == toPort && pdp->bytes + length <= PDP_QUEUE && pdp->datagrams.size() < PDP_COUNT) {
			const uint8_t *bytes = (const uint8_t *)data;
			pdp->datagrams.push_back({from, false, fromPort, Bytes(bytes, bytes + length)});
			pdp->bytes += length;
		}
	}
}

uint32_t PotooLanAccept(uint32_t from, uint16_t fromPort, uint16_t toPort) {
	SceNetEtherAddr mac;
	if (!MacOf(from, &mac)) {
		return 0;
	}
	std::lock_guard<std::mutex> guard(g_lock);
	Listener *listener = FindListener(toPort, nullptr);
	if (!g_open || !listener || listener->waiting.size() >= WAITING_COUNT) {
		return 0;
	}
	StreamRef stream = MakeStream();
	stream->peer = mac;
	stream->peerPort = fromPort;
	listener->waiting.push_back(stream);
	return stream->id;
}

bool PotooLanReceive(uint32_t id, const void *data, int32_t length) {
	std::lock_guard<std::mutex> guard(g_lock);
	StreamRef stream = Find(id);
	if (!stream || stream->closed || length < 0 || (length && !data)) {
		return false;
	}
	Take(*stream, data, length);
	g_changed.notify_all();
	return !stream->closed;
}

void PotooLanClosed(uint32_t id) {
	std::lock_guard<std::mutex> guard(g_lock);
	if (StreamRef stream = Find(id)) {
		stream->closed = true;
		g_changed.notify_all();
	}
}

extern "C" {

// The relay client.

int init_aemu_postoffice(bool) { return 0; }
int pump_enet_aemu_postoffice() { return 1; }
void deinit_aemu_postoffice() {}
void set_close_delay_aemu_postoffice(int) {}

void *pdp_create_v4(const struct aemu_postoffice_sock_addr *, const char *mac, int port, bool, bool, bool (*)(void *), void *, int *state) {
	std::lock_guard<std::mutex> guard(g_lock);
	if (!g_open) {
		*state = AEMU_POSTOFFICE_CLIENT_SESSION_NETWORK;
		return nullptr;
	}
	Pdp *pdp = new Pdp();
	memcpy(pdp->mac.data, mac, sizeof(pdp->mac.data));
	pdp->port = (uint16_t)port;
	g_pdps.push_back(pdp);
	*state = AEMU_POSTOFFICE_CLIENT_OK;
	return pdp;
}

void *pdp_create_v6(const struct aemu_postoffice_sock6_addr *, const char *, int, bool, bool, bool (*)(void *), void *, int *state) {
	*state = AEMU_POSTOFFICE_CLIENT_SESSION_NETWORK;
	return nullptr;
}

void pdp_delete(void *handle) {
	std::lock_guard<std::mutex> guard(g_lock);
	g_pdps.erase(std::remove(g_pdps.begin(), g_pdps.end(), (Pdp *)handle), g_pdps.end());
	delete (Pdp *)handle;
}

int pdp_send(void *handle, const char *mac, int port, const char *data, int length, bool) {
	if (length < 0 || length > AEMU_POSTOFFICE_PDP_BLOCK_MAX) {
		return AEMU_POSTOFFICE_CLIENT_OUT_OF_MEMORY;
	}
	const bool own = IsLocal(mac);
	uint32_t to = 0;
	if (!own && !AddressOf(mac, &to)) {
		return AEMU_POSTOFFICE_CLIENT_OK;
	}
	SendingGuard guard;
	const uint16_t from = ((Pdp *)handle)->port;
	if (own) {
		for (Pdp *pdp : g_pdps) {
			if (pdp->port == port && pdp->bytes + length <= PDP_QUEUE && pdp->datagrams.size() < PDP_COUNT) {
				pdp->datagrams.push_back({0, true, from, Bytes(data, data + length)});
				pdp->bytes += length;
			}
		}
	} else if (g_open && g_outgoingBytes + length <= OUTGOING_QUEUE) {
		Queue({Outgoing::DATAGRAM, 0, from, to, (uint16_t)port, Bytes(data, data + length)});
	}
	return g_open ? AEMU_POSTOFFICE_CLIENT_OK : AEMU_POSTOFFICE_CLIENT_SESSION_DEAD;
}

int pdp_recv(void *handle, char *mac, int *port, char *data, int *length, bool) {
	Pdp *pdp = (Pdp *)handle;
	while (true) {
		Pdp::Datagram datagram;
		{
			std::lock_guard<std::mutex> guard(g_lock);
			if (pdp->datagrams.empty()) {
				return g_open ? AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK : AEMU_POSTOFFICE_CLIENT_SESSION_DEAD;
			}
			if ((int)pdp->datagrams.front().data.size() > *length) {
				*length = (int)pdp->datagrams.front().data.size();
				return AEMU_POSTOFFICE_CLIENT_SESSION_DATA_TRUNC;
			}
			datagram = std::move(pdp->datagrams.front());
			pdp->datagrams.pop_front();
			pdp->bytes -= datagram.data.size();
		}
		// Who sent it is what the room says, and only someone in the game's group counts.
		SceNetEtherAddr from;
		if (datagram.own) {
			getLocalMac(&from);
		} else if (!MacOf(datagram.from, &from)) {
			continue;
		}
		memcpy(mac, from.data, sizeof(from.data));
		*port = datagram.port;
		*length = (int)datagram.data.size();
		if (*length) {
			memcpy(data, datagram.data.data(), *length);
		}
		return AEMU_POSTOFFICE_CLIENT_OK;
	}
}

int pdp_peek_next_size(void *handle) {
	std::lock_guard<std::mutex> guard(g_lock);
	Pdp *pdp = (Pdp *)handle;
	return pdp->datagrams.empty() ? AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK : (int)pdp->datagrams.front().data.size();
}

int pdp_buffered_data_size(void *handle) {
	std::lock_guard<std::mutex> guard(g_lock);
	return (int)((Pdp *)handle)->bytes;
}

int pdp_send_buf_not_full(void *) {
	std::lock_guard<std::mutex> guard(g_lock);
	return g_open ? 1 : AEMU_POSTOFFICE_CLIENT_SESSION_DEAD;
}

bool pdp_is_dead(void *) {
	std::lock_guard<std::mutex> guard(g_lock);
	return !g_open;
}

void *ptp_listen_v4(const struct aemu_postoffice_sock_addr *, const char *mac, int port, bool, bool (*)(void *), void *, int *state) {
	std::lock_guard<std::mutex> guard(g_lock);
	if (!g_open) {
		*state = AEMU_POSTOFFICE_CLIENT_SESSION_NETWORK;
		return nullptr;
	}
	Listener *listener = new Listener();
	memcpy(listener->mac.data, mac, sizeof(listener->mac.data));
	listener->port = (uint16_t)port;
	g_listeners.push_back(listener);
	*state = AEMU_POSTOFFICE_CLIENT_OK;
	return listener;
}

void *ptp_listen_v6(const struct aemu_postoffice_sock6_addr *, const char *, int, bool, bool (*)(void *), void *, int *state) {
	*state = AEMU_POSTOFFICE_CLIENT_SESSION_NETWORK;
	return nullptr;
}

void *ptp_accept(void *handle, char *mac, int *port, bool, bool, bool (*)(void *), void *, int *state) {
	SendingGuard guard;
	Listener *listener = (Listener *)handle;
	while (!listener->waiting.empty()) {
		StreamRef stream = listener->waiting.front();
		listener->waiting.pop_front();
		if (stream->closed) {
			g_streams.erase(stream->id);
			continue;
		}
		memcpy(mac, stream->peer.data, sizeof(stream->peer.data));
		*port = stream->peerPort;
		SendFrame(*stream, FRAME_ACCEPTED, 0);
		g_changed.notify_all();
		*state = AEMU_POSTOFFICE_CLIENT_OK;
		return new StreamRef(stream);
	}
	*state = g_open ? AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK : AEMU_POSTOFFICE_CLIENT_SESSION_DEAD;
	return nullptr;
}

void *ptp_connect_v4(const struct aemu_postoffice_sock_addr *, const char *mac, int port, const char *toMac, int toPort, bool, bool, bool (*abort)(void *), void *abortContext, int *state) {
	const bool own = IsLocal(toMac);
	uint32_t to = 0;
	*state = AEMU_POSTOFFICE_CLIENT_SESSION_NETWORK;
	if (!own && !AddressOf(toMac, &to)) {
		return nullptr;
	}
	SendingGuard sending;
	std::unique_lock<std::mutex> &guard = sending.lock;
	if (!g_open) {
		return nullptr;
	}
	StreamRef stream;
	if (own) {
		Listener *listener = FindListener((uint16_t)toPort, toMac);
		if (!listener) {
			return nullptr;
		}
		stream = MakeStream();
		stream->self = MakeStream();
		stream->self->self = stream;
		memcpy(stream->self->peer.data, mac, sizeof(stream->self->peer.data));
		stream->self->peerPort = port;
		listener->waiting.push_back(stream->self);
	} else {
		stream = MakeStream();
		Queue({Outgoing::OPEN, stream->id, (uint16_t)port, to, (uint16_t)toPort});
		PassOn(guard);
	}
	const auto limit = std::chrono::steady_clock::now() + CONNECT_LIMIT;
	while (!stream->accepted && !stream->closed && g_open && std::chrono::steady_clock::now() < limit && !(abort && abort(abortContext))) {
		g_changed.wait_for(guard, std::chrono::milliseconds(50));
	}
	if (!stream->accepted) {
		Close(stream);
		return nullptr;
	}
	*state = AEMU_POSTOFFICE_CLIENT_OK;
	return new StreamRef(stream);
}

void *ptp_connect_v6(const struct aemu_postoffice_sock6_addr *, const char *, int, const char *, int, bool, bool, bool (*)(void *), void *, int *state) {
	*state = AEMU_POSTOFFICE_CLIENT_SESSION_NETWORK;
	return nullptr;
}

int ptp_send(void *handle, const char *data, int length, bool) {
	SendingGuard guard;
	Stream &stream = *Ref(handle);
	if (length < 0 || length > AEMU_POSTOFFICE_PTP_BLOCK_MAX) {
		return AEMU_POSTOFFICE_CLIENT_OUT_OF_MEMORY;
	}
	if (stream.closed) {
		return AEMU_POSTOFFICE_CLIENT_SESSION_DEAD;
	}
	if (stream.unread && stream.unread + length > PTP_WINDOW) {
		return AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK;
	}
	stream.unread += length;
	SendFrame(stream, FRAME_DATA, length, data);
	return AEMU_POSTOFFICE_CLIENT_OK;
}

int ptp_recv(void *handle, char *data, int *length, bool) {
	SendingGuard guard;
	Stream &stream = *Ref(handle);
	if (stream.blocks.empty()) {
		return stream.closed ? AEMU_POSTOFFICE_CLIENT_SESSION_DEAD : AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK;
	}
	const Bytes &block = stream.blocks.front();
	if ((int)block.size() > *length) {
		*length = (int)block.size();
		return AEMU_POSTOFFICE_CLIENT_SESSION_DATA_TRUNC;
	}
	*length = (int)block.size();
	if (*length) {
		memcpy(data, block.data(), *length);
	}
	stream.blocks.pop_front();
	stream.blockBytes -= *length;
	SendFrame(stream, FRAME_TAKEN, *length);
	return AEMU_POSTOFFICE_CLIENT_OK;
}

void ptp_close(void *handle) {
	SendingGuard guard;
	Close(Ref(handle));
	delete (StreamRef *)handle;
}

void ptp_listen_close(void *handle) {
	SendingGuard guard;
	Listener *listener = (Listener *)handle;
	for (const StreamRef &stream : listener->waiting) {
		Close(stream);
	}
	g_listeners.erase(std::remove(g_listeners.begin(), g_listeners.end(), listener), g_listeners.end());
	delete listener;
}

int ptp_peek_next_size(void *handle) {
	std::lock_guard<std::mutex> guard(g_lock);
	const Stream &stream = *Ref(handle);
	if (stream.blocks.empty()) {
		return stream.closed ? AEMU_POSTOFFICE_CLIENT_SESSION_DEAD : AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK;
	}
	return (int)stream.blocks.front().size();
}

int ptp_send_buf_not_full(void *handle) {
	std::lock_guard<std::mutex> guard(g_lock);
	const Stream &stream = *Ref(handle);
	return stream.closed ? AEMU_POSTOFFICE_CLIENT_SESSION_DEAD : stream.unread < PTP_WINDOW;
}

int ptp_listen_has_request(void *handle) {
	std::lock_guard<std::mutex> guard(g_lock);
	return !((Listener *)handle)->waiting.empty();
}

bool ptp_is_dead(void *handle) {
	std::lock_guard<std::mutex> guard(g_lock);
	return !handle || Ref(handle)->closed;
}

bool ptp_listen_is_dead(void *) {
	std::lock_guard<std::mutex> guard(g_lock);
	return !g_open;
}

// The socket calls under the ad hoc server client.

int native_connect_tcp_sock(const struct aemu_postoffice_sock_addr *to, const struct aemu_postoffice_sock_addr *, const struct aemu_postoffice_sock6_addr *, const struct aemu_postoffice_sock6_addr *, bool (*)(void *), void *) {
	SendingGuard guard;
	if (!g_open || !to) {
		return -1;
	}
	StreamRef stream = MakeStream();
	stream->raw = true;
	Queue({Outgoing::OPEN, stream->id, 0, ntohl(to->addr), ntohs(to->port)});
	return (int)stream->id;
}

int native_close_tcp_sock(int id) {
	SendingGuard guard;
	if (StreamRef stream = Find(id)) {
		Close(stream);
	}
	return 0;
}

int native_send(int id, const char *data, int length) {
	SendingGuard guard;
	StreamRef stream = Find(id);
	if (!stream || stream->closed || !g_open || length < 0) {
		return -1;  // the only error its caller stops at
	}
	Queue({Outgoing::SEND, stream->id, 0, 0, 0, Bytes(data, data + length)});
	return length;
}

int native_peek(int id, char *data, int length) {
	std::lock_guard<std::mutex> guard(g_lock);
	StreamRef stream = Find(id);
	if (!stream || length < 0) {
		return -1;
	}
	const int count = std::min(length, (int)stream->incoming.size());
	if (count == 0) {
		return stream->closed ? 0 : AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK;
	}
	memcpy(data, stream->incoming.data(), count);
	return count;
}

int native_recv(int id, char *data, int length) {
	const int count = native_peek(id, data, length);
	if (count > 0) {
		std::lock_guard<std::mutex> guard(g_lock);
		if (StreamRef stream = Find(id)) {
			stream->incoming.erase(stream->incoming.begin(), stream->incoming.begin() + count);
		}
	}
	return count;
}

bool native_send_buf_not_full(int) { return true; }

bool native_hung_up(int id) {
	std::lock_guard<std::mutex> guard(g_lock);
	StreamRef stream = Find(id);
	return !stream || stream->closed;
}

void native_wait(int id, bool forWrite, int milliseconds) {
	std::unique_lock<std::mutex> guard(g_lock);
	StreamRef stream = Find(id);
	if (stream && !forWrite) {
		g_changed.wait_for(guard, std::chrono::milliseconds(milliseconds), [&] { return stream->closed || !stream->incoming.empty(); });
	}
}

}
