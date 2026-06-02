//
// Created by fu on 11/17/19.
//

#ifndef REALTIME_ASR_SESSION_H
#define REALTIME_ASR_SESSION_H

#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <chrono>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <atomic>
#include <vector>


#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/asio/strand.hpp>
#ifdef WITH_SSL
#include <boost/beast/ssl.hpp>
#include <boost/beast/websocket/ssl.hpp>
#endif
#include "const.h"
#include "common/log.h"
#include "common/json_writer.h"
#include "common/map_any.h"


namespace realtime_asr {
namespace beast = boost::beast;         // from <boost/beast.hpp>
namespace websocket = beast::websocket; // from <boost/beast/websocket.hpp>
namespace net = boost::asio;            // from <boost/asio.hpp>
namespace ssl = boost::asio::ssl;       // from <boost/asio/ssl.hpp>
using tcp = boost::asio::ip::tcp;       // from <boost/asio/ip/tcp.hpp>
/**
 * 发送音频数据及收到识别结果
 * 1. 连接
 * 1.1 DNS解析
 * 1.2 连接端口
 * 1.3 websocket升级握手
 * 2. 连接成功后发送数据
 * 2.1 发送开始参数帧
 * 2.2 实时发送音频数据帧
 * 2.3 库接收识别结果
 * 2.4 发送结束帧
关闭连接
 */
class Session : public std::enable_shared_from_this<Session> {


public:

#ifdef WITH_SSL
    // Resolver and socket require an io_context
    explicit Session(net::io_context &ioc, std::istream &stream, ssl::context &ctx);
#else

    explicit Session(net::io_context &ioc, std::istream &stream);

#endif

    void run();


private:
    tcp::resolver resolver_;
#ifdef WITH_SSL
    websocket::stream<beast::ssl_stream<beast::tcp_stream>> ws_;
#else
    websocket::stream<beast::tcp_stream> ws_;
#endif
    beast::flat_buffer buffer_;
    std::unique_ptr<char> read_buffer_;
    std::istream &stream_;

    static constexpr std::size_t FRAME_SIZE = 5120;
    static constexpr std::size_t MAX_BUFFER_FRAMES = 128;
    static constexpr int MAX_RETRIES = 3;
    static constexpr int INITIAL_RETRY_DELAY_MS = 1000;

    net::steady_timer timer_;
    std::mutex queue_mutex_;
    std::deque<std::vector<char>> audio_queue_;
    std::atomic<bool> stream_eof_{false};
    std::atomic<int> retry_count_{0};
    std::atomic<bool> is_reconnecting_{false};

    void on_resolve(beast::error_code ec, tcp::resolver::results_type results);

    void on_connect(beast::error_code ec, tcp::resolver::results_type::endpoint_type);

#ifdef WITH_SSL
    void on_ssl_handshake(beast::error_code ec);
#endif

    void handshake();

    void on_handshake(beast::error_code ec);

    void on_write(beast::error_code ec, std::size_t bytes_transferred);

    void on_timer(beast::error_code ec);

    void schedule_audio_send();

    void buffer_audio_frames();

    bool send_next_buffered_frame();

    void try_reconnect();

    void on_reconnect_timer(beast::error_code ec);

    void on_finish_write(beast::error_code ec, std::size_t bytes_transferred);

    void on_read(beast::error_code ec, std::size_t bytes_transferred);

    std::string gene_start_params();

    std::string gene_finish_params();

    std::string gene_uuid();
};
}

#endif //REALTIME_ASR_SESSION_H
