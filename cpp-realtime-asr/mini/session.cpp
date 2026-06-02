//
// Created by fu on 11/17/19.
//

#include "session.h"
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>

namespace realtime_asr {

#ifdef WITH_SSL
Session::Session(net::io_context &ioc, std::istream &stream, ssl::context &ctx)
        : ioc_(ioc),
          ssl_ctx_(&ctx),
          resolver_(net::make_strand(ioc)),
          stream_(stream),
          audio_timer_(ioc),
          reconnect_timer_(ioc),
          pending_write_type_(PendingWriteType::None),
          write_in_progress_(false),
          stream_ended_(false),
          finish_frame_sent_(false),
          reconnecting_(false),
          reconnect_attempts_(0),
          reconnect_delay_(kInitialReconnectDelayMs) {
    create_websocket();
}
#else
Session::Session(net::io_context &ioc, std::istream &stream)
        : ioc_(ioc),
          resolver_(net::make_strand(ioc)),
          stream_(stream),
          audio_timer_(ioc),
          reconnect_timer_(ioc),
          pending_write_type_(PendingWriteType::None),
          write_in_progress_(false),
          stream_ended_(false),
          finish_frame_sent_(false),
          reconnecting_(false),
          reconnect_attempts_(0),
          reconnect_delay_(kInitialReconnectDelayMs) {
    create_websocket();
}
#endif

void Session::create_websocket() {
#ifdef WITH_SSL
    ws_.reset(new WebsocketStream(net::make_strand(ioc_), *ssl_ctx_));
#else
    ws_.reset(new WebsocketStream(net::make_strand(ioc_)));
#endif
}

void Session::run() {
    LOG(INFO) << "try to resolve: " << HOST << ":" << PORT;
    resolver_.async_resolve(HOST, std::to_string(PORT),
                            beast::bind_front_handler(&Session::on_resolve, shared_from_this()));
}

void Session::on_resolve(beast::error_code ec, tcp::resolver::results_type results) {
    if (ec) {
        start_reconnect("resolve", ec);
        return;
    }

    beast::get_lowest_layer(*ws_).expires_after(std::chrono::milliseconds(2000));
    beast::get_lowest_layer(*ws_).async_connect(results,
                                                beast::bind_front_handler(&Session::on_connect, shared_from_this()));
}

void Session::on_connect(beast::error_code ec, tcp::resolver::results_type::endpoint_type) {
    if (ec) {
        start_reconnect("connect", ec);
        return;
    }
#ifdef WITH_SSL
    ws_->next_layer().async_handshake(ssl::stream_base::client, beast::bind_front_handler(
            &Session::on_ssl_handshake, shared_from_this()));
#else
    handshake();
#endif
}

void Session::handshake() {
    beast::get_lowest_layer(*ws_).expires_never();

    websocket::stream_base::timeout opt{
            std::chrono::milliseconds(2000),
            std::chrono::milliseconds(10000),
            false
    };
    ws_->set_option(opt);

    std::string path = PATH + "?sn=" + gene_uuid();
    LOG(INFO) << "URI: " << HOST << path;
    ws_->async_handshake(HOST, path, beast::bind_front_handler(&Session::on_handshake, shared_from_this()));
}

#ifdef WITH_SSL
void Session::on_ssl_handshake(beast::error_code ec) {
    if (ec) {
        start_reconnect("ssl handshake", ec);
        return;
    }
    handshake();
}
#endif

void Session::on_handshake(beast::error_code ec) {
    if (ec) {
        start_reconnect("handshake", ec);
        return;
    }

    reconnecting_ = false;
    reconnect_attempts_ = 0;
    reconnect_delay_ = std::chrono::milliseconds(kInitialReconnectDelayMs);
    write_in_progress_ = false;
    pending_write_type_ = PendingWriteType::None;

    ws_->async_read(buffer_, beast::bind_front_handler(
            &Session::on_read,
            shared_from_this()));

    control_frame_ = gene_start_params();
    pending_write_type_ = PendingWriteType::Start;
    write_in_progress_ = true;
    ws_->binary(false);
    LOG(INFO) << "try to send START Frame :" << control_frame_;
    ws_->async_write(net::buffer(control_frame_), beast::bind_front_handler(
            &Session::on_write, shared_from_this()));
}

void Session::start_audio_timer() {
    if (stream_ended_ || reconnecting_) {
        return;
    }

    audio_timer_.expires_after(std::chrono::milliseconds(160));
    audio_timer_.async_wait(beast::bind_front_handler(&Session::on_audio_timer, shared_from_this()));
}

void Session::on_audio_timer(beast::error_code ec) {
    if (ec == net::error::operation_aborted) {
        return;
    }
    if (ec) {
        LOG(ERROR) << "audio timer: " << ec.value() << ": " << ec.message();
        return;
    }
    if (reconnecting_ || stream_ended_) {
        return;
    }

    bool queue_full = false;
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        queue_full = audio_queue_.size() >= kMaxAudioQueueFrames;
    }

    if (!queue_full) {
        stream_.read(read_buffer_.data(), kAudioFrameBytes);
        std::streamsize bytes_read = stream_.gcount();
        if (bytes_read > 0) {
            std::vector<char> frame(read_buffer_.begin(), read_buffer_.begin() + bytes_read);
            std::lock_guard<std::mutex> lock(queue_mutex_);
            audio_queue_.push(std::move(frame));
        } else {
            stream_ended_ = true;
        }
    }

    send_next_frame();

    if (!stream_ended_) {
        start_audio_timer();
    }
}

void Session::send_next_frame() {
    if (reconnecting_ || write_in_progress_) {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (!audio_queue_.empty()) {
            outbound_audio_frame_ = std::move(audio_queue_.front());
            audio_queue_.pop();
        }
    }

    if (!outbound_audio_frame_.empty()) {
        pending_write_type_ = PendingWriteType::Audio;
        write_in_progress_ = true;
        ws_->auto_fragment(false);
        ws_->binary(true);
        ws_->async_write(net::buffer(outbound_audio_frame_), beast::bind_front_handler(
                &Session::on_write, shared_from_this()));
        return;
    }

    if (!stream_ended_ || finish_frame_sent_) {
        return;
    }

    control_frame_ = gene_finish_params();
    pending_write_type_ = PendingWriteType::Finish;
    write_in_progress_ = true;
    ws_->binary(false);
    LOG(INFO) << "try to send FINISH Frame :" << control_frame_;
    ws_->async_write(net::buffer(control_frame_), beast::bind_front_handler(
            &Session::on_finish_write, shared_from_this()));
}

void Session::on_write(beast::error_code ec, std::size_t bytes_transferred) {
    LOG(DEBUG) << bytes_transferred << " writen ";
    if (ec) {
        start_reconnect("write", ec);
        return;
    }

    PendingWriteType completed_write = pending_write_type_;
    pending_write_type_ = PendingWriteType::None;
    write_in_progress_ = false;

    if (completed_write == PendingWriteType::Audio) {
        outbound_audio_frame_.clear();
    }

    if (completed_write == PendingWriteType::Start) {
        start_audio_timer();
    }

    send_next_frame();
}

void Session::on_finish_write(beast::error_code ec, std::size_t bytes_transferred) {
    LOG(INFO) << bytes_transferred << " writen ; last Frame sent";
    if (ec) {
        pending_write_type_ = PendingWriteType::None;
        write_in_progress_ = false;
        start_reconnect("write last Frame", ec);
        return;
    }

    pending_write_type_ = PendingWriteType::None;
    write_in_progress_ = false;
    finish_frame_sent_ = true;
}

void Session::on_read(beast::error_code ec, std::size_t bytes_transferred) {
    if (ec) {
        if (ec == websocket::error::closed && finish_frame_sent_) {
            return;
        }
        start_reconnect("read", ec);
        return;
    }

    LOG(INFO) << "recieve data size: " << bytes_transferred << "; " << beast::make_printable(buffer_.data());
    buffer_.consume(buffer_.size());
    ws_->async_read(buffer_, beast::bind_front_handler(
            &Session::on_read, shared_from_this()));
}

void Session::start_reconnect(const char *what, beast::error_code ec) {
    LOG(ERROR) << what << ": " << ec.value() << ": " << ec.message();

    if (reconnecting_) {
        return;
    }
    if (reconnect_attempts_ >= kMaxReconnectAttempts) {
        LOG(ERROR) << "reconnect exhausted after " << reconnect_attempts_ << " attempts";
        return;
    }

    reconnecting_ = true;
    reset_connection();

    std::chrono::milliseconds delay = reconnect_delay_;
    ++reconnect_attempts_;
    reconnect_delay_ = std::chrono::milliseconds(reconnect_delay_.count() * 2);

    LOG(INFO) << "schedule reconnect attempt " << reconnect_attempts_ << " after " << delay.count() << " ms";
    reconnect_timer_.expires_after(delay);
    reconnect_timer_.async_wait(beast::bind_front_handler(&Session::on_reconnect_timer, shared_from_this()));
}

void Session::on_reconnect_timer(beast::error_code ec) {
    if (ec == net::error::operation_aborted) {
        return;
    }
    if (ec) {
        LOG(ERROR) << "reconnect timer: " << ec.value() << ": " << ec.message();
        return;
    }

    reconnecting_ = false;
    create_websocket();
    run();
}

void Session::reset_connection() {
    audio_timer_.cancel();
    reconnect_timer_.cancel();
    buffer_.consume(buffer_.size());
    outbound_audio_frame_.clear();
    control_frame_.clear();
    pending_write_type_ = PendingWriteType::None;
    write_in_progress_ = false;

    beast::error_code ignored_ec;
    resolver_.cancel();
    if (ws_) {
        beast::get_lowest_layer(*ws_).socket().shutdown(tcp::socket::shutdown_both, ignored_ec);
        beast::get_lowest_layer(*ws_).socket().close(ignored_ec);
    }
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
