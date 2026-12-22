#pragma once

#include "core/io/stream_peer_tcp.h"
#include "core/io/tcp_server.h"
#include "core/os/mutex.h"
#include "core/os/thread.h"
#include "core/templates/safe_refcount.h"

// A small HTTP server for MCP's "Streamable HTTP" transport. Network traffic is handled on its
// own thread; complete, authorized requests are queued for the main thread, which answers
// them with respond() whenever it is ready.
class MCPServer {
public:
	struct Request {
		uint64_t ticket = 0;
		String body;
	};

private:
	struct Connection {
		uint64_t ticket = 0; // Non-zero while the main thread is working on a request.
		Ref<StreamPeerTCP> tcp;
		LocalVector<uint8_t> in;
		LocalVector<uint8_t> out;
		uint32_t out_position = 0;
		int64_t body_start = -1;
		int64_t body_size = 0;
		bool keep_alive = true;
		bool closing = false;
		uint64_t last_activity = 0;
	};
	struct Response {
		uint64_t ticket = 0;
		int status = 0;
		String body;
	};

	static constexpr int MAX_HEADER = 64 * 1024;
	static constexpr int MAX_BODY = 32 * 1024 * 1024;
	static constexpr int MAX_CONNECTIONS = 64;

	Ref<TCPServer> tcp_server;
	Thread thread;
	SafeFlag quit;
	Mutex mutex;
	List<Request> requests;
	List<Response> responses;
	List<Connection> connections;
	uint64_t next_ticket = 1;
	String token;
	int port = 0;

	static void _thread_main(void *p_self);
	bool _poll();
	void _read(Connection &p_connection);
	void _parse(Connection &p_connection);
	void _send(Connection &p_connection, int p_status, const String &p_body, const String &p_extra_headers = String());

public:
	Error start(int p_port, const String &p_token);
	void stop();
	int get_port() const { return port; }
	bool take_request(Request &r_request);
	void respond(uint64_t p_ticket, int p_status, const String &p_body);

	~MCPServer();
};
