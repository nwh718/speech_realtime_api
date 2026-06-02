//
// Created by fu on 11/17/19.
//

#include "session.h"
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <cmath>

namespace realtime_asr {

#define CHECK_EC_RETURN(ec, what) do {\
    if (ec){\
        LOG(ERROR) << what << ": " << ec.value() << ": " << ec.message();\
        return;\
    }\
}while(0);

#define CHECK_EC_TRY_RECONNECT(ec, what) do {\
    if (ec) {\
        LOG(ERROR) << what << ": " << ec.value() << ": " << ec.message();\
        try_reconnect();\
        return;\
    }\
}while(0);

#ifdef WITH_SSL
Session::Session(net::io_context &ioc, std::istream &stream, ssl::context &ctx)
        : resolver_(net::make_strand(ioc)), stream_(stream),
          read_buffer_(new char[FRAME_SIZE]),
          ws_(net::make_strand(ioc), ctx),
          timer_(net::make_strand(ioc)) {
}
#else

Session::Session(net::io_context &ioc, std::istream &stream)
        : resolver_{net::make_strand(ioc)}, stream_{stream},
          read_buffer_{new char[FRAME_SIZE]},
          ws_{net::make_strand(ioc)},
          timer_{net::make_strand(ioc)} {
}

#endif

void Session::run() {
    LOG(INFO) << "try to resolve: " << HOST << ":" << PORT;
    resolver_.async_resolve(HOST, std::to_string(PORT),
                            beast::bind_front_handler(&Session::on_resolve, shared_from_this()));
}

void Session::on_resolve(beast::error_code ec, tcp::resolver::results_type results) {
    CHECK_EC_TRY_RECONNECT(ec, "resolve");

    beast::get_lowest_layer(ws_).expires_after(std::chrono::milliseconds(2000));
    beast::get_lowest_layer(ws_).async_connect(results,
                                               beast::bind_front_handler(&Session::on_connect, shared_from_this()));
}

void Session::on_connect(beast::error_code ec, tcp::resolver::results_type::endpoint_type) {
    CHECK_EC_TRY_RECONNECT(ec, "connect");
#ifdef WITH_SSL
    ws_.next_layer().async_handshake(ssl::stream_base::client, beast::bind_front_handler(
            &Session::on_ssl_handshake, shared_from_this()));
#else
    handshake();
#endif
}

void Session::handshake() {
    beast::get_lowest_layer(ws_).expires_never();

    websocket::stream_base::timeout opt{
            std::chrono::milliseconds(2000),
            std::chrono::milliseconds(10000),
            false
    };
    ws_.set_option(opt);

    std::string path = PATH + "?sn=" + gene_uuid();
    LOG(INFO) << "URI: " << HOST << path;
    ws_.async_handshake(HOST, path, beast::bind_front_handler(&Session::on_handshake, shared_from_this()));
}

#ifdef WITH_SSL
void Session::on_ssl_handshake(beast::error_code ec) {
    CHECK_EC_TRY_RECONNECT(ec, "on_ssl_handshake");
    handshake();
}
#endif

void Session::on_handshake(beast::error_code ec) {
    CHECK_EC_TRY_RECONNECT(ec, "handshake");

    retry_count_ = 0;
    is_reconnecting_ = false;

    ws_.async_read(buffer_, beast::bind_front_handler(
            &Session::on_read, shared_from_this()));

    std::string start_json = gene_start_params();
    LOG(INFO) << "try to send START Frame :" << start_json;
    ws_.async_write(net::buffer(start_json), beast::bind_front_handler(
            &Session::on_write, shared_from_this()));
}

// ─── 改进1: on_write 不再同步 read + sleep ───
// ─── 改进2: 从缓冲队列取帧发送 ───
// ─── 改进3: 写失败时触发指数退避重连 ───
void Session::on_write(beast::error_code ec, std::size_t bytes_transferred) {
    LOG(DEBUG) << bytes_transferred << " writen ";
    CHECK_EC_TRY_RECONNECT(ec, "write");

    if (send_next_buffered_frame()) {
        schedule_audio_send();
    } else if (stream_eof_ && audio_queue_.empty()) {
        ws_.binary(false);
        std::string finish_json = gene_finish_params();
        LOG(INFO) << "try to send FINISH Frame :" << finish_json;
        ws_.async_write(net::buffer(finish_json), beast::bind_front_handler(
                &Session::on_finish_write, shared_from_this()));
    }
}

// ─── 改进1核心: steady_timer 替换 sleep_for ───
void Session::on_timer(beast::error_code ec) {
    if (ec == net::error::operation_aborted) {
        return;
    }
    CHECK_EC_RETURN(ec, "timer");

    if (send_next_buffered_frame()) {
        schedule_audio_send();
    } else if (stream_eof_ && audio_queue_.empty()) {
        ws_.binary(false);
        std::string finish_json = gene_finish_params();
        LOG(INFO) << "try to send FINISH Frame :" << finish_json;
        ws_.async_write(net::buffer(finish_json), beast::bind_front_handler(
                &Session::on_finish_write, shared_from_this()));
    }
}

void Session::schedule_audio_send() {
    buffer_audio_frames();
    timer_.expires_after(std::chrono::milliseconds(160));
    timer_.async_wait(beast::bind_front_handler(
            &Session::on_timer, shared_from_this()));
}

// ─── 改进2核心: 线程安全音频缓冲队列 ───
void Session::buffer_audio_frames() {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    while (audio_queue_.size() < MAX_BUFFER_FRAMES && !stream_eof_) {
        if (stream_) {
            stream_.read(read_buffer_.get(), FRAME_SIZE);
            std::streamsize count = stream_.gcount();
            if (count > 0) {
                audio_queue_.emplace_back(read_buffer_.get(), read_buffer_.get() + count);
            }
            if (!stream_ || count == 0) {
                stream_eof_ = true;
            }
        } else {
            stream_eof_ = true;
        }
    }
}

bool Session::send_next_buffered_frame() {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    if (audio_queue_.empty()) {
        return false;
    }
    std::vector<char> frame = std::move(audio_queue_.front());
    audio_queue_.pop_front();

    ws_.auto_fragment(false);
    ws_.binary(true);
    ws_.async_write(net::buffer(frame.data(), frame.size()),
                    beast::bind_front_handler(&Session::on_write, shared_from_this()));
    return true;
}

// ─── 改进3核心: 指数退避自动重连 ───
void Session::try_reconnect() {
    if (is_reconnecting_.exchange(true)) {
        return;
    }

    int current_retry = retry_count_.fetch_add(1) + 1;
    if (current_retry > MAX_RETRIES) {
        LOG(ERROR) << "max retries (" << MAX_RETRIES << ") exceeded, giving up";
        is_reconnecting_ = false;
        return;
    }

    int delay_ms = INITIAL_RETRY_DELAY_MS * static_cast<int>(std::pow(2, current_retry - 1));
    LOG(INFO) << "reconnect attempt " << current_retry << "/" << MAX_RETRIES
              << ", delay " << delay_ms << "ms";

    beast::error_code close_ec;
    ws_.close(websocket::close_code::normal, close_ec);
    if (close_ec) {
        LOG(DEBUG) << "ws close during reconnect: " << close_ec.message();
    }

    timer_.expires_after(std::chrono::milliseconds(delay_ms));
    timer_.async_wait(beast::bind_front_handler(
            &Session::on_reconnect_timer, shared_from_this()));
}

void Session::on_reconnect_timer(beast::error_code ec) {
    if (ec) {
        LOG(ERROR) << "reconnect timer error: " << ec.message();
        is_reconnecting_ = false;
        return;
    }

    LOG(INFO) << "reconnecting...";
#ifdef WITH_SSL
    beast::get_lowest_layer(ws_).expires_after(std::chrono::milliseconds(2000));
    resolver_.async_resolve(HOST, std::to_string(PORT),
                            beast::bind_front_handler(&Session::on_resolve, shared_from_this()));
#else
    resolver_.async_resolve(HOST, std::to_string(PORT),
                            beast::bind_front_handler(&Session::on_resolve, shared_from_this()));
#endif
}

void Session::on_finish_write(beast::error_code ec, std::size_t bytes_transferred) {
    LOG(INFO) << bytes_transferred << " writen ; last Frame sent";
    CHECK_EC_RETURN(ec, "write last Frame");
}

void Session::on_read(beast::error_code ec, std::size_t bytes_transferred) {
    CHECK_EC_RETURN(ec, "read");
    LOG(INFO) << "recieve data size: " << bytes_transferred << "; " << beast::make_printable(buffer_.data());
    buffer_.consume(buffer_.size());
    ws_.async_read(buffer_, beast::bind_front_handler(
            &Session::on_read, shared_from_this()));
}

std::string Session::gene_start_params() {
    auto data = create_map();
    data["appid"] = APPID;
    data["appkey"] = APPKEY;
    data["dev_pid"] = DEV_PID;
    data["cuid"] = "your_self_defined_user_id";
    data["format"] = "pcm";
    data["sample"] = 16000;
    auto params = create_map();
    params["type"] = "START";
    params["data"] = data;
    return JsonWriter::to_string(params);
}

std::string Session::gene_finish_params() {
    auto params = create_map();
    params["type"] = "FINISH";
    return JsonWriter::to_string(params);
}

std::string Session::gene_uuid() {
    boost::uuids::uuid a_uuid = boost::uuids::random_generator()();
    return boost::uuids::to_string(a_uuid);
}

}
