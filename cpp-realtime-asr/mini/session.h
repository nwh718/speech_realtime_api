//
// Created by fu on 11/17/19.
//

#ifndef REALTIME_ASR_SESSION_H
#define REALTIME_ASR_SESSION_H

#include <array>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <vector>

#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>
#ifdef WITH_SSL
#include <boost/beast/ssl.hpp>
#include <boost/beast/websocket/ssl.hpp>
#endif
#include "const.h"
#include "common/log.h"
#include "common/json_writer.h"
#include "common/map_any.h"


namespace realtime_asr {
namespace beast = boost::beast;
namespace websocket = beast::websocket;
namespace net = boost::asio;
namespace ssl = boost::asio::ssl;
using tcp = boost::asio::ip::tcp;

class Session : public std::enable_shared_from_this<Session> {
public:
#ifdef WITH_SSL
    using WebsocketStream = websocket::stream<beast::ssl_stream<beast::tcp_stream>>;

    explicit Session(net::io_context &ioc, std::istream &stream, ssl::context &ctx);
#else
    using WebsocketStream = websocket::stream<beast::tcp_stream>;

    explicit Session(net::io_context &ioc, std::istream &stream);
#endif

    void run();

private:
    enum class PendingWriteType {
        None,
        Start,
        Audio,
        Finish
    };

    static const std::size_t kAudioFrameBytes = 5120;
    static const std::size_t kMaxAudioQueueFrames = 128;
    static const int kInitialReconnectDelayMs = 1000;
    static const int kMaxReconnectAttempts = 3;

    net::io_context &ioc_;
#ifdef WITH_SSL
    ssl::context *ssl_ctx_;
#endif
    tcp::resolver resolver_;
    std::unique_ptr<WebsocketStream> ws_;
    beast::flat_buffer buffer_;
    std::array<char, kAudioFrameBytes> read_buffer_;
    std::istream &stream_;
    net::steady_timer audio_timer_;
    net::steady_timer reconnect_timer_;
    std::queue<std::vector<char>> audio_queue_;
    std::mutex queue_mutex_;
    std::vector<char> outbound_audio_frame_;
    std::string control_frame_;
    PendingWriteType pending_write_type_;
    bool write_in_progress_;
    bool stream_ended_;
    bool finish_frame_sent_;
    bool reconnecting_;
    int reconnect_attempts_;
    std::chrono::milliseconds reconnect_delay_;

    void create_websocket();
    void start_audio_timer();
    void on_audio_timer(beast::error_code ec);
    void send_next_frame();
    void start_reconnect(const char *what, beast::error_code ec);
    void on_reconnect_timer(beast::error_code ec);
    void reset_connection();

    void on_resolve(beast::error_code ec, tcp::resolver::results_type results);
    void on_connect(beast::error_code ec, tcp::resolver::results_type::endpoint_type);

#ifdef WITH_SSL
    void on_ssl_handshake(beast::error_code ec);
#endif

    void handshake();
    void on_handshake(beast::error_code ec);
    void on_write(beast::error_code ec, std::size_t bytes_transferred);
    void on_finish_write(beast::error_code ec, std::size_t bytes_transferred);
    void on_read(beast::error_code ec, std::size_t bytes_transferred);
    std::string gene_start_params();
    std::string gene_finish_params();
    std::string gene_uuid();
};
}

#endif //REALTIME_ASR_SESSION_H
