//
// Created by fu on 11/17/19.
//

#include "session.h"
// 生产uuid
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>


namespace realtime_asr {

// ec 不为0表示有错误发送
#define CHECK_EC_RETURN(ec, what) do {\
    if (ec){\
        LOG(ERROR) << what << ": " << ec.value() << ": " << ec.message();\
        return;\
    }\
}while(0);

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
#ifdef WITH_SSL
Session::Session(net::io_context &ioc, std::istream &stream, ssl::context &ctx)
        : resolver_(net::make_strand(ioc)), stream_(stream),
          audio_timer_(net::make_strand(ioc)),
          reconnect_timer_(net::make_strand(ioc)),
          read_buffer_(new char[5120]),
          ws_(net::make_strand(ioc), ctx) {

}
#else

Session::Session(net::io_context &ioc, std::istream &stream)
        : resolver_{net::make_strand(ioc)}, stream_{stream},
          audio_timer_(net::make_strand(ioc)),
          reconnect_timer_(net::make_strand(ioc)),
          read_buffer_{new char[5120]},
          ws_{net::make_strand(ioc)} {

}

#endif

/**
 * 开始运行
 */
void Session::run() {
    // 1.1 DNS解析，解析后调用on_resolve
    LOG(INFO) << "try to resolve: " << HOST << ":" << PORT;
    resolver_.async_resolve(HOST, std::to_string(PORT),
                            beast::bind_front_handler(&Session::on_resolve, shared_from_this()));
}

/**
 *
 * 1.2 连接端口， 回调on_connect
 * @param ec
 * @param results
 */
void Session::on_resolve(beast::error_code ec, tcp::resolver::results_type results) {
    CHECK_EC_RETURN(ec, "resolve");

    // Set the timeout for the operation
    beast::get_lowest_layer(ws_).expires_after(std::chrono::milliseconds(2000));

    // Make the connection on the IP address we get from a lookup
    beast::get_lowest_layer(ws_).async_connect(results,
                                               beast::bind_front_handler(&Session::on_connect, shared_from_this()));
}

/**
 * 1.3 websocket升级握手，回调on_handshake
 *
 * @param ec
 */
void Session::on_connect(beast::error_code ec, tcp::resolver::results_type::endpoint_type) {
    CHECK_EC_RETURN(ec, "connect");
#ifdef WITH_SSL
    ws_.next_layer().async_handshake(ssl::stream_base::client, beast::bind_front_handler(
            &Session::on_ssl_handshake, shared_from_this()));
#else
    handshake();
#endif

}

void Session::handshake() {
    // Turn off the timeout on the tcp_stream, because
    // the websocket stream has its own timeout system.
    beast::get_lowest_layer(ws_).expires_never();

    // 设置超时参数
    websocket::stream_base::timeout opt{
            std::chrono::milliseconds(2000),   // handshake timeout
            std::chrono::milliseconds(10000),        // idle timeout
            false
    }; // if(ec == beast::error::timeout)
    ws_.set_option(opt);

    // Perform the websocket handshake
    std::string path = PATH + "?sn=" + gene_uuid();
    LOG(INFO) << "URI: " << HOST << path;
    ws_.async_handshake(HOST, path, beast::bind_front_handler(&Session::on_handshake, shared_from_this()));
}

#ifdef WITH_SSL
void Session::on_ssl_handshake(beast::error_code ec) {
    CHECK_EC_RETURN(ec, "on_ssl_handshake");
    handshake();
}
#endif

/**
 * 2.1 发送开始参数帧， 回调on_write
 *
 * @param ec
 */
void Session::on_handshake(beast::error_code ec) {
    CHECK_EC_RETURN(ec, "handshake");

    // 接收回调
    ws_.async_read(buffer_, beast::bind_front_handler(
            &Session::on_read,
            shared_from_this()));
    std::string start_json = gene_start_params();
    LOG(INFO) << "try to send START Frame :" << start_json;
    
    // START 帧不能用 current_send_buffer_ 发送（或者专门为其分配），为了简单直接用 string
    // 但 string 会被销毁，应该存入 current_send_buffer_
    current_send_buffer_.assign(start_json.begin(), start_json.end());
    ws_.async_write(net::buffer(current_send_buffer_), beast::bind_front_handler(
            &Session::on_write, shared_from_this()));

    // 开始定时读取音频
    start_audio_timer();
}

/**
 * 2.2 实时发送音频数据帧，回调on_write
 * 2.4 音频流结束，发送结束帧，回调on_finish_write
 * @param ec
 * @param bytes_transferred
 */
void Session::on_write(beast::error_code ec, std::size_t bytes_transferred) {
    LOG(DEBUG) << bytes_transferred << " writen ";
    is_writing_ = false;

    if (ec) {
        LOG(ERROR) << "write error: " << ec.value() << ": " << ec.message();
        do_reconnect();
        return;
    }
    
    reconnect_attempts_ = 0; // 成功发送，重置重连次数
    do_write_next();
}

void Session::do_write_next() {
    if (is_writing_) return;

    std::vector<char> buf;
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (!audio_queue_.empty()) {
            buf = std::move(audio_queue_.front());
            audio_queue_.pop_front();
        }
    }

    if (!buf.empty()) {
        is_writing_ = true;
        current_send_buffer_ = std::move(buf);
        ws_.auto_fragment(false);
        ws_.binary(true);
        ws_.async_write(net::buffer(current_send_buffer_), beast::bind_front_handler(
                &Session::on_write, shared_from_this()));
    } else if (is_finished_) {
        is_writing_ = true;
        ws_.binary(false);
        std::string finish_json = gene_finish_params();
        LOG(INFO) << "try to send FINISH Frame :" << finish_json;
        current_send_buffer_.assign(finish_json.begin(), finish_json.end());
        ws_.async_write(net::buffer(current_send_buffer_), beast::bind_front_handler(
                &Session::on_finish_write, shared_from_this()));
    }
}

void Session::start_audio_timer() {
    if (is_finished_) return;
    // 使用 steady_timer 替代 sleep
    audio_timer_.expires_after(std::chrono::milliseconds(160));
    audio_timer_.async_wait(beast::bind_front_handler(&Session::on_audio_timer, shared_from_this()));
}

void Session::on_audio_timer(beast::error_code ec) {
    if (ec) return;

    if (stream_ && !is_finished_) {
        std::vector<char> buf(5120);
        stream_.read(buf.data(), buf.size());
        if (stream_.gcount() > 0) {
            buf.resize(stream_.gcount());
            std::lock_guard<std::mutex> lock(queue_mutex_);
            if (audio_queue_.size() < 128) {
                audio_queue_.push_back(std::move(buf));
            } else {
                LOG(WARNING) << "Audio queue full, dropping frame";
            }
        }
        if (!stream_ || stream_.eof()) {
            is_finished_ = true;
        } else {
            start_audio_timer();
        }
        // 尝试发送
        do_write_next();
    }
}

void Session::do_reconnect() {
    if (reconnect_attempts_ >= 3) {
        LOG(ERROR) << "Max reconnect attempts reached. Giving up.";
        return;
    }

    int delay = 1000 * (1 << reconnect_attempts_);
    reconnect_attempts_++;
    LOG(INFO) << "Reconnecting in " << delay << " ms (attempt " << reconnect_attempts_ << "/3)";

    is_writing_ = false;

    reconnect_timer_.expires_after(std::chrono::milliseconds(delay));
    reconnect_timer_.async_wait([this](beast::error_code ec) {
        if (!ec) {
            // 重新开始连接流程
            run();
        }
    });
}

/**
 * 结束帧写回调
 *
 * @param ec
 * @param bytes_transferred
 */
void Session::on_finish_write(beast::error_code ec, std::size_t bytes_transferred) {
    LOG(INFO) << bytes_transferred << " writen ; last Frame sent";
    CHECK_EC_RETURN(ec, "write last Frame");
}


/**
 * 2.3 库接收识别结果， 回调on_read
 * @param ec
 * @param bytes_transferred
 */
void Session::on_read(beast::error_code ec, std::size_t bytes_transferred) {
    CHECK_EC_RETURN(ec, "read");
    LOG(INFO) << "recieve data size: " << bytes_transferred << "; " << beast::make_printable(buffer_.data());
    buffer_.consume(buffer_.size());
    ws_.async_read(buffer_, beast::bind_front_handler(
            &Session::on_read, shared_from_this()));
}

/**
 * 开始帧参数
 * @return
 */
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

/**
 * 结束帧参数
 * @return
 */
std::string Session::gene_finish_params() {
    auto params = create_map();
    params["type"] = "FINISH";
    return JsonWriter::to_string(params);
}

/**
 * 生成uuid
 * @return
 */
std::string Session::gene_uuid() {
    boost::uuids::uuid a_uuid = boost::uuids::random_generator()();
    return boost::uuids::to_string(a_uuid);
}

}
