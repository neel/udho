#ifndef UDHO_NET_CHANNEL_H
#define UDHO_NET_CHANNEL_H

#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <cassert>
#include <cstdint>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream_base.hpp>
#include <boost/system/error_code.hpp>
#include <udho/net/transport.h>
#include <udho/utils/misc.h>
#include <boost/asio/associated_executor.hpp>
#include <boost/asio/bind_executor.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/post.hpp>

namespace udho{
namespace net{

/**
 * @brief Provides shared connection-opening policy for a transport.
 * @tparam TransportT Transport whose streams are prepared by the channel.
 *
 * @note `async_open()` is the legacy listener API and may temporarily own a
 *       stream. Once the supervisor owns stable connections it will be removed
 *       and the non-owning `async_start()` API will be renamed to `async_open()`.
 */
template <typename TransportT>
struct channel;

/** @brief Plain HTTP channel over TCP. */
template <>
struct channel<transports::http>{
    using transport_type = transports::http;
    using endpoint_type  = typename transport_type::endpoint_type;
    using host_type      = boost::asio::ip::address;
    using port_type      = std::optional<boost::asio::ip::port_type>;
    using socket_type    = typename transport_type::socket_type;
    using stream_type    = typename transport_type::stream_type;
    using stream_termination = udho::utils::misc::detail::stream_termination<stream_type>;
    using stream_available   = udho::utils::misc::detail::stream_available<stream_type>;

    explicit channel(endpoint_type&& endpoint): _endpoint(std::move(endpoint)) {}

    const endpoint_type& endpoint() const noexcept { return _endpoint; }

    endpoint_type remote_endpoint(socket_type& socket, boost::system::error_code& error) const { return socket.remote_endpoint(error); }
    host_type host(const endpoint_type& endpoint) const { return endpoint.address(); }
    port_type port(const endpoint_type& endpoint) const { return endpoint.port(); }

    /** @brief Construct the final caller-owned stream from an accepted socket. */
    stream_type stream(socket_type&& socket) { return std::move(socket); }

    // template <typename HandlerT>
    // void async_open(socket_type&& socket, HandlerT&& handler) {
    //     handler(boost::system::error_code{}, std::move(socket));
    // }

    /** @brief Asynchronously starts a caller-owned stream without taking ownership. */
    template <typename HandlerT>
    void async_start(stream_type& stream, HandlerT&& handler) {
        auto executor = boost::asio::get_associated_executor(handler, stream.get_executor());
        boost::asio::post(executor, [handler = std::forward<HandlerT>(handler)]() mutable { handler(boost::system::error_code{}); });
    }

    template <typename HandlerT>
    void async_terminate(stream_type& stream, HandlerT&& handler) {
        stream_termination::async_apply(stream, std::forward<HandlerT>(handler));
    }

    boost::system::error_code abort(stream_type& stream) {
        return stream_termination::apply(stream);
    }

    std::size_t available(stream_type& stream) {
        return stream_available::apply(stream);
    }

private:
    endpoint_type _endpoint;
};

/** @brief HTTPS channel over TCP. */
template <>
struct channel<transports::https>{
    using transport_type    = transports::https;
    using endpoint_type     = typename transport_type::endpoint_type;
    using host_type         = boost::asio::ip::address;
    using port_type         = std::optional<boost::asio::ip::port_type>;
    using socket_type       = typename transport_type::socket_type;
    using stream_type       = typename transport_type::stream_type;
    using stream_termination = udho::utils::misc::detail::stream_termination<stream_type>;
    using stream_available   = udho::utils::misc::detail::stream_available<stream_type>;
    using ssl_context_type  = boost::asio::ssl::context;
    using stream_ptr_type   = std::unique_ptr<stream_type>;

    explicit channel(endpoint_type&& endpoint): _endpoint(std::move(endpoint)), _ssl(ssl_context_type::tls_server), _counter(0) {}

    const endpoint_type& endpoint() const noexcept { return _endpoint; }

    endpoint_type remote_endpoint(socket_type& socket, boost::system::error_code& error) const { return socket.remote_endpoint(error); }
    host_type host(const endpoint_type& endpoint) const { return endpoint.address(); }
    port_type port(const endpoint_type& endpoint) const { return endpoint.port(); }

    ssl_context_type& ssl() { return _ssl; }
    const ssl_context_type& ssl() const { return _ssl; }

    /** @brief Construct a caller-owned TLS stream from an accepted TCP socket. */
    stream_type stream(socket_type&& socket) { return stream_type(std::move(socket), _ssl); }

    boost::system::error_code credentials(const std::string& certificate_chain_file, const std::string& private_key_file, ssl_context_type::file_format format = ssl_context_type::pem) {
        boost::system::error_code error;
        _ssl.use_certificate_chain_file(certificate_chain_file, error);
        if(error) return error;
        _ssl.use_private_key_file(private_key_file, format, error);
        return error;
    }

    // template <typename HandlerT>
    // void async_open(socket_type&& socket, HandlerT&& handler) {
    //     auto executor = boost::asio::get_associated_executor(handler, socket.get_executor());

    //     std::uint64_t id = _counter++;
    //     auto result = _staged.emplace(id, std::make_unique<stream_type>(std::move(socket), _ssl));
    //     assert(result.second);

    //     stream_ptr_type& stream_ptr = result.first->second;
    //     stream_ptr->async_handshake(boost::asio::ssl::stream_base::server,
    //         boost::asio::bind_executor(executor, [this, id, handler = std::forward<HandlerT>(handler)](boost::system::error_code error) mutable {
    //             auto it = _staged.find(id);
    //             assert(it != _staged.end());

    //             stream_ptr_type stream_ptr = std::move(it->second);
    //             _staged.erase(it);
    //             handler(error, std::move(*stream_ptr));
    //         })
    //     );
    // }

    /** @brief Performs a TLS handshake on a caller-owned stream. */
    template <typename HandlerT>
    void async_start(stream_type& stream, HandlerT&& handler) {
        auto executor = boost::asio::get_associated_executor(handler, stream.get_executor());
        stream.async_handshake(boost::asio::ssl::stream_base::server, boost::asio::bind_executor(executor, std::forward<HandlerT>(handler)));
    }

    template <typename HandlerT>
    void async_terminate(stream_type& stream, HandlerT&& handler) { stream_termination::async_apply(stream, std::forward<HandlerT>(handler)); }

    boost::system::error_code abort(stream_type& stream) { return stream_termination::apply(stream); }


    std::size_t available(stream_type& stream) {
        return stream_available::apply(stream);
    }

private:
    endpoint_type    _endpoint;
    ssl_context_type _ssl;
    std::uint64_t    _counter;
    // TODO Remove legacy staging when the supervisor owns stable connections and uses async_start().
    // Until then add a strand-serialized periodic TLS-handshake sweep, a staging limit, and stop-time cancellation/draining.
    std::map<std::uint64_t, stream_ptr_type> _staged;
};

/** @brief Plain channel over a local stream protocol socket. */
template <>
struct channel<transports::local>{
    using transport_type = transports::local;
    using endpoint_type  = typename transport_type::endpoint_type;
    using host_type      = std::string;
    using port_type      = std::optional<boost::asio::ip::port_type>;
    using socket_type    = typename transport_type::socket_type;
    using stream_type    = typename transport_type::stream_type;
    using stream_termination = udho::utils::misc::detail::stream_termination<stream_type>;
    using stream_available   = udho::utils::misc::detail::stream_available<stream_type>;

    explicit channel(endpoint_type&& endpoint): _endpoint(std::move(endpoint)) {}

    const endpoint_type& endpoint() const noexcept { return _endpoint; }

    endpoint_type remote_endpoint(socket_type& socket, boost::system::error_code& error) const { return socket.remote_endpoint(error); }
    host_type host(const endpoint_type& endpoint) const { return endpoint.path(); }
    port_type port(const endpoint_type&) const { return std::nullopt; }

    /** @brief Construct the final caller-owned stream from an accepted socket. */
    stream_type stream(socket_type&& socket) { return std::move(socket); }

    // template <typename HandlerT>
    // void async_open(socket_type&& socket, HandlerT&& handler) {
    //     handler(boost::system::error_code{}, std::move(socket));
    // }

    /** @brief Asynchronously starts a caller-owned stream without taking ownership. */
    template <typename HandlerT>
    void async_start(stream_type& stream, HandlerT&& handler) {
        auto executor = boost::asio::get_associated_executor(handler, stream.get_executor());
        boost::asio::post(executor, [handler = std::forward<HandlerT>(handler)]() mutable { handler(boost::system::error_code{}); });
    }

    template <typename HandlerT>
    void async_terminate(stream_type& stream, HandlerT&& handler) { stream_termination::async_apply(stream, std::forward<HandlerT>(handler)); }

    boost::system::error_code abort(stream_type& stream) { return stream_termination::apply(stream); }

    std::size_t available(stream_type& stream) {
        return stream_available::apply(stream);
    }

private:
    endpoint_type _endpoint;
};

/** @brief Pass-through channel for Beast test streams. */
template <>
struct channel<transports::testing>{
    using transport_type = transports::testing;
    using endpoint_type  = std::size_t;
    using host_type      = std::string;
    using port_type      = std::optional<boost::asio::ip::port_type>;
    using socket_type    = typename transport_type::socket_type;
    using stream_type    = typename transport_type::stream_type;
    using stream_termination = udho::utils::misc::detail::stream_termination<stream_type>;
    using stream_available   = udho::utils::misc::detail::stream_available<stream_type>;

    channel() = default;

    const endpoint_type& endpoint() const noexcept { return _endpoint; }

    endpoint_type remote_endpoint(socket_type&, boost::system::error_code& error) const {
        error.clear();
        return endpoint_type{};
    }

    host_type host(endpoint_type) const { return host_type{}; }
    port_type port(endpoint_type) const { return std::nullopt; }

    /** @brief Transfer a caller-created test stream into connection ownership. */
    stream_type stream(socket_type&& socket) { return std::move(socket); }

    // template <typename HandlerT>
    // void async_open(socket_type&& socket, HandlerT&& handler) {
    //     handler(boost::system::error_code{}, std::move(socket));
    // }

    /** @brief Asynchronously starts a caller-owned test stream without taking ownership. */
    template <typename HandlerT>
    void async_start(stream_type& stream, HandlerT&& handler) {
        auto executor = boost::asio::get_associated_executor(handler, stream.get_executor());
        boost::asio::post(executor, [handler = std::forward<HandlerT>(handler)]() mutable { handler(boost::system::error_code{}); });
    }

    template <typename HandlerT>
    void async_terminate(stream_type& stream, HandlerT&& handler) { stream_termination::async_apply(stream, std::forward<HandlerT>(handler)); }

    boost::system::error_code abort(stream_type& stream) { return stream_termination::apply(stream); }

    std::size_t available(stream_type& stream) {
        return stream_available::apply(stream);
    }

private:
    endpoint_type _endpoint{};
};

namespace channels{

using http    = channel<transports::http>;
using https   = channel<transports::https>;
using local   = channel<transports::local>;
using testing = channel<transports::testing>;

}

}
}

#endif // UDHO_NET_CHANNEL_H
