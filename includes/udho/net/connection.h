#ifndef UDHO_NET_CONNECTION_H
#define UDHO_NET_CONNECTION_H

#include <chrono>
#include <cstddef>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <boost/asio/associated_executor.hpp>
#include <boost/asio/bind_executor.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/system/error_code.hpp>
#include <udho/net/channel.h>

namespace udho{
namespace net{

/** @brief Transport lifecycle managed by the connection owner. */
enum class connection_state{
    opening,
    active,
    closing,
    closed,
    error
};

/**
 * @brief Owns a transport stream and borrows its shared channel policy.
 * @tparam ChannelT Channel policy used to start and abort the transport stream.
 *
 * @note The supervisor-owned lifecycle emplaces each connection in stable
 *       storage before calling async_start(). Constructors therefore accept an
 *       already-constructed final stream.
 * @note ready_at() and finished_at() return a default-constructed time point until
 *       their milestones are reached. finished_at() records when termination or
 *       abort begins, not when asynchronous stream shutdown completes.
 */
template <typename ChannelT>
class basic_connection{
public:
    using channel_type    = ChannelT;
    using endpoint_type   = typename channel_type::endpoint_type;
    using host_type       = typename channel_type::host_type;
    using port_type       = typename channel_type::port_type;
    using stream_type     = typename channel_type::stream_type;
    using next_layer_type = stream_type;
    using executor_type   = typename stream_type::executor_type;
    using id_type         = std::size_t;
    using clock_type      = std::chrono::steady_clock;
    using time_point_type = typename clock_type::time_point;
    using state_type      = connection_state;

    basic_connection(id_type id, time_point_type accepted, channel_type& channel, endpoint_type remote, stream_type&& stream) noexcept(std::is_nothrow_move_constructible<endpoint_type>::value && std::is_nothrow_move_constructible<stream_type>::value)
        : _id(id)
        , _accepted_at(accepted), _ready_at(), _finished_at()
        , _state(state_type::opening)
        , _channel(channel)
        , _remote(std::move(remote))
        , _stream(std::move(stream))
        , _running(false)
    {}

    basic_connection(const basic_connection&) = delete;
    basic_connection& operator=(const basic_connection&) = delete;
    basic_connection(basic_connection&&) = default;
    basic_connection& operator=(basic_connection&&) = default;

    id_type id() const noexcept { return _id; }

    const endpoint_type& source() const noexcept { return _channel.endpoint(); }
    const endpoint_type& remote() const noexcept { return _remote; }
    host_type remote_host() const { return _channel.host(_remote); }
    port_type remote_port() const { return _channel.port(_remote); }

    time_point_type accepted_at() const noexcept { return _accepted_at; }
    time_point_type ready_at() const noexcept { return _ready_at; }
    time_point_type finished_at() const noexcept { return _finished_at; }

    bool ready() const noexcept { return _ready_at != time_point_type{}; }
    bool finished() const noexcept { return _finished_at != time_point_type{}; }

    state_type state() const noexcept { return _state; }

    executor_type get_executor() noexcept(noexcept(std::declval<stream_type&>().get_executor())) { return _stream.get_executor(); }

    template <typename MutableBufferSequenceT, typename CompletionTokenT>
    decltype(auto) async_read_some(const MutableBufferSequenceT& buffers, CompletionTokenT&& token) { return _stream.async_read_some(buffers, std::forward<CompletionTokenT>(token)); }

    template <typename ConstBufferSequenceT, typename CompletionTokenT>
    decltype(auto) async_write_some(const ConstBufferSequenceT& buffers, CompletionTokenT&& token) { return _stream.async_write_some(buffers, std::forward<CompletionTokenT>(token)); }

    /**
     * @brief Asynchronously starts the caller-owned transport stream through its channel policy.
     *
     * This operation is single-shot. On success the connection becomes active.
     * The ready timestamp is recorded immediately before that transition.
     * On failure the stream is synchronously aborted and the connection enters
     * the error state. The completion handler may destroy this connection; no
     * member is accessed after it is invoked.
     *
     * @tparam HandlerT Completion handler callable as `void(error_code)`.
     * @param handler Completion handler whose associated executor is preserved.
     * @throws std::logic_error if the connection is not startable.
     */
    template <typename HandlerT>
    void async_start(HandlerT&& handler) {
        if(_state != state_type::opening || _running) throw std::logic_error("Connection cannot be started");

        using handler_type = typename std::decay<HandlerT>::type;
        handler_type completion(std::forward<HandlerT>(handler));
        auto executor = boost::asio::get_associated_executor(completion, get_executor());
        _running = true;

        try {
            _channel.async_start(_stream, boost::asio::bind_executor(executor, [this, completion = std::move(completion)](boost::system::error_code error) mutable {
                if(_state == state_type::error) {
                    if(!error) error = boost::asio::error::operation_aborted;
                } else if(error) {
                    abort();
                } else {
                    _ready_at = clock_type::now();
                    _state = state_type::active;
                }
                completion(error);
            }));
        } catch(...) {
            _running = false;
            throw;
        }
    }

    /**
     * @brief Records the terminal timestamp, aborts the transport, and enters the error state.
     * @return Error reported while closing the transport.
     * @note Outstanding asynchronous handlers may run after this function returns.
     */
    boost::system::error_code abort() {
        if(!finished()) _finished_at = clock_type::now();
        _state = state_type::error;
        return _channel.abort(_stream);
    }

    std::size_t available() {
        return _channel.available(_stream);
    }

    /**
     * @brief Asynchronously terminates the underlying transport stream.
     *
     * The connection must remain alive until the completion handler is invoked.
     * The finished timestamp records initiation of this operation; it is not a
     * stream-shutdown completion timestamp.
     * Calls and state inspection must be serialized through the same execution
     * context. The completion handler receives the termination error code and may
     * destroy this connection; no member is accessed after it is invoked.
     *
     * @tparam HandlerT Completion handler callable as `void(error_code)`.
     * @param handler Completion handler whose associated executor is preserved.
     * @throws std::logic_error if the connection is not active.
     */
    template <typename HandlerT>
    void async_terminate(HandlerT&& handler) {
        if(_state != state_type::active) throw std::logic_error("Connection is not active");

        using handler_type = typename std::decay<HandlerT>::type;
        handler_type completion(std::forward<HandlerT>(handler));
        auto executor = boost::asio::get_associated_executor(completion, get_executor());
        const state_type previous = _state;
        const time_point_type previous_finished = _finished_at;
        _finished_at = clock_type::now();
        _state = state_type::closing;

        try {
            _channel.async_terminate(_stream,
                [this, executor = std::move(executor), completion = std::move(completion)](boost::system::error_code error) mutable {
                    boost::asio::post(executor, [this, completion = std::move(completion), error]() mutable {
                        if(_state != state_type::error) _state = state_type::closed;
                        completion(error);
                    });
                }
            );
        } catch(...) {
            _state = previous;
            _finished_at = previous_finished;
            throw;
        }
    }

    stream_type& stream() noexcept { return _stream; }
    const stream_type& stream() const noexcept { return _stream; }

    next_layer_type& next_layer() noexcept { return _stream; }
    const next_layer_type& next_layer() const noexcept { return _stream; }

    udho::utils::misc::portable_socket_id native_handle() { return udho::utils::misc::native_handle(_stream); }

private:
    id_type         _id;
    time_point_type _accepted_at;
    time_point_type _ready_at;
    time_point_type _finished_at;
    state_type      _state;
    channel_type&   _channel;
    endpoint_type   _remote;
    stream_type     _stream;
    bool            _running;
};

template <typename ChannelT>
using connection = basic_connection<ChannelT>;


namespace connections{

using http    = connection<channels::http>;
using https   = connection<channels::https>;
using local   = connection<channels::local>;

/** @brief Paired Beast-stream connection fixture for direct asynchronous tests. */
class testing: public connection<channels::testing>{
public:
    using base_type       = connection<channels::testing>;
    using channel_type    = channels::testing;
    using stream_type     = typename base_type::stream_type;
    using id_type         = typename base_type::id_type;
    using clock_type      = typename base_type::clock_type;

    testing(boost::asio::io_context& io, channel_type& channel, id_type id = 1): testing(io, channel, stream_type(io), id) {}

    testing(boost::asio::io_context& io, channel_type& channel, stream_type&& stream, id_type id = 1) : base_type(id, clock_type::now(), channel, channel.endpoint(), std::move(stream)), _stream_out(io) {
        base_type::stream().connect(_stream_out);
    }

    testing(const testing&) = delete;
    testing& operator=(const testing&) = delete;
    testing(testing&&) = delete;
    testing& operator=(testing&&) = delete;

    stream_type& out() noexcept { return _stream_out; }
    const stream_type& out() const noexcept { return _stream_out; }

private:
    stream_type _stream_out;
};

}

}
}

#endif // UDHO_NET_CONNECTION_H
