//
// Created by fu on 11/17/19.
//

#include "session.h"
// 生产uuid
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>


namespace realtime_asr {

// ec 不为0表示有错误发送
#define CHECK_EC_RECONNECT(ec, what) do {\
    if (ec){\
        LOG(ERROR) << what << ": " << ec.value() << ": " << ec.message();\
        start_reconnect();\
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
          read_buffer_(new char[5120]),
          ws_(net::make_strand(ioc), ctx),
          state_(ConnectionState::DISCONNECTED),
          timer_(net::make_strand(ioc)),
          reconnect_attempts_(0),
          start_frame_sent_(false),
          finish_frame_needed_(false) {

}
#else

Session::Session(net::io_context &ioc, std::istream &stream)
        : resolver_{net::make_strand(ioc)}, stream_{stream},
          read_buffer_{new char[5120]},
          ws_{net::make_strand(ioc)},
          state_(ConnectionState::DISCONNECTED),
          timer_(net::make_strand(ioc)),
          reconnect_attempts_(0),
          start_frame_sent_(false),
          finish_frame_needed_(false) {

}

#endif

void Session::reset_connection() {
    state_ = ConnectionState::DISCONNECTED;
    start_frame_sent_ = false;
}

void Session::start_reconnect() {
    if (reconnect_attempts_ >= MAX_RECONNECT_ATTEMPTS) {
        LOG(ERROR) << "Max reconnect attempts reached, giving up";
        return;
    }
    
    state_ = ConnectionState::RECONNECTING;
    reconnect_attempts_++;
    
    int delay = INITIAL_RECONNECT_DELAY_MS * (1 << (reconnect_attempts_ - 1));
    LOG(INFO) << "Attempting to reconnect in " << delay << " ms (attempt " << reconnect_attempts_ << "/" << MAX_RECONNECT_ATTEMPTS << ")";
    
    timer_.expires_after(std::chrono::milliseconds(delay));
    timer_.async_wait(beast::bind_front_handler(&Session::on_reconnect_timer, shared_from_this()));
}

void Session::on_reconnect_timer(beast::error_code ec) {
    if (ec) {
        LOG(ERROR) << "Reconnect timer error: " << ec.message();
        return;
    }
    
    if (state_ != ConnectionState::RECONNECTING) {
        return;
    }
    
    run();
}

/**
 * 开始运行
 */
void Session::run() {
    reset_connection();
    state_ = ConnectionState::CONNECTING;
    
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
    CHECK_EC_RECONNECT(ec, "resolve");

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
    CHECK_EC_RECONNECT(ec, "connect");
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
    current_sn_ = gene_uuid();
    std::string path = PATH + "?sn=" + current_sn_;
    LOG(INFO) << "URI: " << HOST << path;
    ws_.async_handshake(HOST, path, beast::bind_front_handler(&Session::on_handshake, shared_from_this()));
}

#ifdef WITH_SSL
void Session::on_ssl_handshake(beast::error_code ec) {
    CHECK_EC_RECONNECT(ec, "on_ssl_handshake");
    handshake();
}
#endif

/**
 * 2.1 发送开始参数帧， 回调on_write
 *
 * @param ec
 */
void Session::on_handshake(beast::error_code ec) {
    CHECK_EC_RECONNECT(ec, "handshake");
    
    state_ = ConnectionState::CONNECTED;
    reconnect_attempts_ = 0;
    
    LOG(INFO) << "Connected successfully";

    // 接收回调
    ws_.async_read(buffer_, beast::bind_front_handler(
            &Session::on_read,
            shared_from_this()));
    
    // 启动音频采集定时器
    start_audio_timer();
    
    // 如果之前没有发送开始帧，现在发送
    if (!start_frame_sent_) {
        std::string start_json = gene_start_params();
        LOG(INFO) << "try to send START Frame :" << start_json;
        ws_.binary(false);
        ws_.async_write(net::buffer(start_json), beast::bind_front_handler(
                &Session::on_write, shared_from_this()));
    } else {
        // 开始帧已发送，直接发送队列中的数据
        send_next_frame();
    }
}

void Session::start_audio_timer() {
    timer_.expires_after(std::chrono::milliseconds(160));
    timer_.async_wait(beast::bind_front_handler(&Session::on_audio_timer, shared_from_this()));
}

void Session::on_audio_timer(beast::error_code ec) {
    if (ec) {
        LOG(ERROR) << "Audio timer error: " << ec.message();
        return;
    }
    
    if (stream_) {
        stream_.read(read_buffer_.get(), 5120);
        size_t bytes_read = stream_.gcount();
        
        if (bytes_read > 0) {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            if (audio_queue_.size() < MAX_QUEUE_SIZE) {
                audio_queue_.emplace(read_buffer_.get(), bytes_read, true);
            } else {
                LOG(WARNING) << "Audio queue full, dropping frame";
            }
        }
    } else if (!finish_frame_needed_) {
        // 音频流结束，添加结束帧
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (audio_queue_.size() < MAX_QUEUE_SIZE) {
            std::string finish_json = gene_finish_params();
            audio_queue_.emplace(finish_json, false);
            finish_frame_needed_ = true;
        }
    }
    
    // 如果连接正常，继续发送
    if (state_ == ConnectionState::CONNECTED) {
        send_next_frame();
        // 继续下一次采集
        start_audio_timer();
    }
}

void Session::send_next_frame() {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    
    if (audio_queue_.empty()) {
        return;
    }
    
    AudioFrame& frame = audio_queue_.front();
    
    ws_.auto_fragment(false);
    ws_.binary(frame.is_binary);
    
    ws_.async_write(net::buffer(frame.data), beast::bind_front_handler(
            &Session::on_write, shared_from_this()));
}

/**
 * 2.2 实时发送音频数据帧，回调on_write
 * 2.4 音频流结束，发送结束帧，回调on_finish_write
 * @param ec
 * @param bytes_transferred
 */
void Session::on_write(beast::error_code ec, std::size_t bytes_transferred) {
    LOG(DEBUG) << bytes_transferred << " writen ";
    CHECK_EC_RECONNECT(ec, "write");
    
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (!audio_queue_.empty()) {
            if (!audio_queue_.front().is_binary && !start_frame_sent_) {
                start_frame_sent_ = true;
            }
            audio_queue_.pop();
        }
    }
    
    // 继续发送下一帧
    send_next_frame();
}

/**
 * 结束帧写回调
 *
 * @param ec
 * @param bytes_transferred
 */
void Session::on_finish_write(beast::error_code ec, std::size_t bytes_transferred) {
    LOG(INFO) << bytes_transferred << " writen ; last Frame sent";
    CHECK_EC_RECONNECT(ec, "write last Frame");
}


/**
 * 2.3 库接收识别结果， 回调on_read
 * @param ec
 * @param bytes_transferred
 */
void Session::on_read(beast::error_code ec, std::size_t bytes_transferred) {
    CHECK_EC_RECONNECT(ec, "read");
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