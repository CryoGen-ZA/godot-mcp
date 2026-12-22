#include "mcp_server.h"

#include "core/os/os.h"

static const char *_status_text(int p_status) {
	switch (p_status) {
		case 200:
			return "OK";
		case 202:
			return "Accepted";
		case 400:
			return "Bad Request";
		case 401:
			return "Unauthorized";
		case 403:
			return "Forbidden";
		case 404:
			return "Not Found";
		case 405:
			return "Method Not Allowed";
		case 411:
			return "Length Required";
		case 413:
			return "Payload Too Large";
		case 431:
			return "Request Header Fields Too Large";
	}
	return "Error";
}

// Takes the same time whether or not the start of the token is right.
static bool _same_secret(const String &p_a, const String &p_b) {
	const CharString a = p_a.utf8();
	const CharString b = p_b.utf8();
	if (a.length() != b.length() || a.length() == 0) {
		return false;
	}
	uint8_t difference = 0;
	for (int i = 0; i < a.length(); i++) {
		difference |= (uint8_t)a[i] ^ (uint8_t)b[i];
	}
	return difference == 0;
}

Error MCPServer::start(int p_port, const String &p_token) {
	ERR_FAIL_COND_V(p_token.is_empty(), ERR_UNCONFIGURED);
	stop();
	tcp_server.instantiate();
	const Error err = tcp_server->listen(p_port, IPAddress("127.0.0.1"));
	if (err != OK) {
		tcp_server.unref();
		return err;
	}
	port = p_port;
	token = p_token;
	quit.clear();
	thread.start(_thread_main, this);
	return OK;
}

void MCPServer::stop() {
	if (thread.is_started()) {
		quit.set();
		thread.wait_to_finish();
	}
	for (Connection &connection : connections) {
		connection.tcp->disconnect_from_host();
	}
	connections.clear();
	requests.clear();
	responses.clear();
	if (tcp_server.is_valid()) {
		tcp_server->stop();
		tcp_server.unref();
	}
	port = 0;
}

MCPServer::~MCPServer() {
	stop();
}

bool MCPServer::take_request(Request &r_request) {
	MutexLock lock(mutex);
	if (requests.is_empty()) {
		return false;
	}
	r_request = requests.front()->get();
	requests.pop_front();
	return true;
}

void MCPServer::respond(uint64_t p_ticket, int p_status, const String &p_body) {
	MutexLock lock(mutex);
	Response response;
	response.ticket = p_ticket;
	response.status = p_status;
	response.body = p_body;
	responses.push_back(response);
}

void MCPServer::_thread_main(void *p_self) {
	MCPServer *self = static_cast<MCPServer *>(p_self);
	while (!self->quit.is_set()) {
		if (!self->_poll()) {
			OS::get_singleton()->delay_usec(self->connections.is_empty() ? 20000 : 3000);
		}
	}
}

bool MCPServer::_poll() {
	bool busy = false;
	const uint64_t now = OS::get_singleton()->get_ticks_msec();

	while (tcp_server->is_connection_available()) {
		Ref<StreamPeerTCP> tcp = tcp_server->take_connection();
		if (tcp.is_null()) {
			break;
		}
		if (connections.size() >= MAX_CONNECTIONS) {
			tcp->disconnect_from_host();
			continue;
		}
		tcp->set_no_delay(true);
		Connection connection;
		connection.tcp = tcp;
		connection.last_activity = now;
		connections.push_back(connection);
		busy = true;
	}

	List<Response> ready;
	{
		MutexLock lock(mutex);
		ready = responses;
		responses.clear();
	}
	for (const Response &response : ready) {
		for (Connection &connection : connections) {
			if (connection.ticket == response.ticket) {
				connection.ticket = 0;
				_send(connection, response.status, response.body);
				busy = true;
				break;
			}
		}
	}

	List<Connection>::Element *E = connections.front();
	while (E) {
		List<Connection>::Element *next = E->next();
		Connection &c = E->get();
		c.tcp->poll();
		bool drop = c.tcp->get_status() != StreamPeerTCP::STATUS_CONNECTED;
		if (!drop && c.out_position < c.out.size()) {
			int sent = 0;
			if (c.tcp->put_partial_data(c.out.ptr() + c.out_position, c.out.size() - c.out_position, sent) != OK) {
				drop = true;
			} else if (sent > 0) {
				c.out_position += sent;
				c.last_activity = now;
				busy = true;
			}
			if (c.out_position >= c.out.size()) {
				c.out.clear();
				c.out_position = 0;
				if (c.closing) {
					drop = true;
				}
			}
		}
		if (!drop && !c.closing) {
			const uint32_t before = c.in.size();
			_read(c);
			busy = busy || c.in.size() != before;
			// One request at a time per connection: the next waits until this one is answered.
			if (c.ticket == 0 && c.out.is_empty() && !c.in.is_empty()) {
				_parse(c);
			}
			if (c.in.size() != before) {
				c.last_activity = now;
			}
		}
		if (c.ticket == 0 && now - c.last_activity > 120000) {
			drop = true;
		}
		if (drop) {
			c.tcp->disconnect_from_host();
			connections.erase(E);
		}
		E = next;
	}
	return busy;
}

void MCPServer::_read(Connection &p_connection) {
	const int available = p_connection.tcp->get_available_bytes();
	if (available <= 0 || p_connection.in.size() > (uint32_t)(MAX_HEADER + MAX_BODY)) {
		return;
	}
	const uint32_t start = p_connection.in.size();
	p_connection.in.resize(start + available);
	int received = 0;
	p_connection.tcp->get_partial_data(p_connection.in.ptr() + start, available, received);
	p_connection.in.resize(start + MAX(received, 0));
}

void MCPServer::_parse(Connection &p_connection) {
	Connection &c = p_connection;
	if (c.body_start < 0) {
		int64_t end = -1;
		for (uint32_t i = 3; i < c.in.size() && i < (uint32_t)MAX_HEADER; i++) {
			if (c.in[i] == '\n' && c.in[i - 1] == '\r' && c.in[i - 2] == '\n' && c.in[i - 3] == '\r') {
				end = i + 1;
				break;
			}
		}
		if (end < 0) {
			if (c.in.size() >= (uint32_t)MAX_HEADER) {
				c.keep_alive = false;
				_send(c, 431, "");
			}
			return;
		}

		const Vector<String> lines = String::utf8((const char *)c.in.ptr(), end).split("\r\n", false);
		const Vector<String> start = lines.is_empty() ? Vector<String>() : lines[0].split(" ");
		HashMap<String, String> headers;
		for (int i = 1; i < lines.size(); i++) {
			const int colon = lines[i].find_char(':');
			if (colon > 0) {
				headers[lines[i].substr(0, colon).to_lower()] = lines[i].substr(colon + 1).strip_edges();
			}
		}
		auto header = [&](const char *p_name) {
			const HashMap<String, String>::Iterator found = headers.find(p_name);
			return found ? found->value : String();
		};
		// After refusing a request its body is not read, so the connection has to end.
		auto refuse = [&](int p_status, const String &p_reason, const String &p_extra = String()) {
			c.keep_alive = false;
			_send(c, p_status, p_reason, p_extra);
		};

		if (start.size() != 3) {
			refuse(400, "Malformed request.");
			return;
		}
		// A web page can make a browser connect here, but it cannot hide its origin, and a
		// rebound domain name shows up in the host. Agents send neither.
		if (headers.has("origin")) {
			refuse(403, "Requests from web pages are not allowed.");
			return;
		}
		const String host = header("host").to_lower();
		if (host != vformat("127.0.0.1:%d", port) && host != vformat("localhost:%d", port)) {
			refuse(403, "Unexpected Host header.");
			return;
		}
		const String authorization = header("authorization");
		if (!authorization.to_lower().begins_with("bearer ") || !_same_secret(authorization.substr(7).strip_edges(), token)) {
			refuse(401, "Missing or wrong token.", "WWW-Authenticate: Bearer\r\n");
			return;
		}
		if (start[1].get_slicec('?', 0) != "/mcp") {
			refuse(404, "The MCP endpoint is /mcp.");
			return;
		}
		if (start[0] != "POST") {
			refuse(405, "", "Allow: POST\r\n");
			return;
		}
		if (headers.has("transfer-encoding") || !header("content-length").is_valid_int()) {
			refuse(411, "Content-Length is required.");
			return;
		}
		c.body_size = header("content-length").to_int();
		if (c.body_size < 0 || c.body_size > MAX_BODY) {
			refuse(413, "The request is too large.");
			return;
		}
		c.body_start = end;
		c.keep_alive = header("connection").to_lower() != "close" && start[2] != "HTTP/1.0";
		if (header("expect").to_lower() == "100-continue" && (int64_t)c.in.size() < c.body_start + c.body_size) {
			const char *proceed = "HTTP/1.1 100 Continue\r\n\r\n";
			c.tcp->put_data((const uint8_t *)proceed, strlen(proceed));
		}
	}

	const int64_t total = c.body_start + c.body_size;
	if ((int64_t)c.in.size() < total) {
		return;
	}
	Request request;
	request.body = String::utf8((const char *)c.in.ptr() + c.body_start, c.body_size);
	const uint32_t rest = c.in.size() - total;
	if (rest > 0) {
		memmove(c.in.ptr(), c.in.ptr() + total, rest);
	}
	c.in.resize(rest);
	c.body_start = -1;

	MutexLock lock(mutex);
	c.ticket = next_ticket++;
	request.ticket = c.ticket;
	requests.push_back(request);
}

void MCPServer::_send(Connection &p_connection, int p_status, const String &p_body, const String &p_extra_headers) {
	const CharString body = p_body.utf8();
	String head = vformat("HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %d\r\nCache-Control: no-store\r\n", p_status, _status_text(p_status), p_status == 200 ? "application/json" : "text/plain; charset=utf-8", body.length());
	head += p_extra_headers;
	head += p_connection.keep_alive ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n";
	const CharString head_utf8 = head.utf8();
	p_connection.out.clear();
	p_connection.out_position = 0;
	p_connection.out.resize(head_utf8.length() + body.length());
	memcpy(p_connection.out.ptr(), head_utf8.get_data(), head_utf8.length());
	if (body.length() > 0) {
		memcpy(p_connection.out.ptr() + head_utf8.length(), body.get_data(), body.length());
	}
	p_connection.closing = !p_connection.keep_alive;
}
