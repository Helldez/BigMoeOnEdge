// How every route of the server's own API reads a request body and answers: JSON with the error
// shape of the protocol a path belongs to, and the event streams' headers and keep-alive. HTTP
// here, no policy.
#pragma once

#include "json_util.h"
#include "stream_keepalive.h"

#include <cpp-httplib/httplib.h>

#include <chrono>
#include <string>

namespace bmoe::server {

// How often an idle event stream is pinged: what keeps it open through a proxy that drops a silent
// connection, and the write that finds a client that stopped reading.
inline constexpr std::chrono::seconds k_event_ping_interval{15};
// How often an idle event stream looks for its client. A stream's place is one of a few, and a UI
// that reloads takes a new one at once: a client that closed its connection must not hold the old
// one until the next ping. The same second a waiting chat turn looks with (TurnQueue::enter), and
// a running one for a client that left (stream_keepalive.h, client_watch.h).
inline constexpr std::chrono::seconds k_event_liveness_poll{1};
// The keep-alive an idle stream gets: an SSE comment, which every client skips.
inline constexpr const char * k_sse_ping = ": ping\n\n";

void send_json(httplib::Response & res, const json & j, int status = 200);

// `error` is for a person; `code`, when the failure has one, is what a client decides on.
void send_error(httplib::Response & res, int status, const std::string & msg, const std::string & code = "");

// The paths of the protocols whose errors have a shape of their own.
bool is_messages_path(const std::string & path);
bool is_responses_path(const std::string & path);

// The error body the protocol of `path` defines: an Anthropic client and a Responses client each
// read only their own shape, from the refusals before routing as much as from a turn. Every other
// path answers in this API's.
void send_path_error(const std::string & path,
                     httplib::Response & res,
                     int status,
                     const std::string & msg,
                     const std::string & code = "");

// Every body this API reads is an object; anything else is refused here, so no handler reads a
// field out of an array or a number. False with the response already sent.
bool parse_body(const httplib::Request & req, httplib::Response & res, json & out);

// The headers of an event stream: never cached, never held back by a buffering proxy.
void begin_sse(httplib::Response & res);

// The writer of one streamed turn on `sink` (stream_keepalive.h): `keepalive` after a ping interval
// of silence, and at once when the connection reads closed, so a client that left stops the turn,
// its prefill included. The stop is this request's own: a write that fails while another client's
// turn runs stops nothing of that turn.
StreamKeepalive make_keepalive(httplib::DataSink & sink, const std::string & keepalive);

} // namespace bmoe::server
