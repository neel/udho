#ifndef UDHO_NET_LISTENER_H
#define UDHO_NET_LISTENER_H

#include <type_traits>
#include <utility>
#include <boost/asio/bind_executor.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <boost/system/error_code.hpp>
#include <udho/logging/macros.h>
#include <udho/net/detail.h>
#include <udho/net/fwd.h>
#include <udho/net/transport.h>

namespace udho{
namespace net{

/**
 * @brief Socket-only accepting front end for a connection supervisor.
 *
 * The listener owns only its endpoint, acceptor, and serialized accept-loop
 * state. Successfully accepted sockets are moved across the supervisor's
 * asynchronous adoption boundary; channel opening, connection construction,
 * storage, and runtime spawning remain supervisor responsibilities.
 * Its strand is distinct from the supervisor strand, although both use the
 * supervisor's borrowed I/O context.
 *
 * @note The listener must outlive its posted stop and all queued accept-loop
 *       handlers. Coordinated shutdown/draining is not implemented yet.
 * @note Moving a listener is supported only before start(); queued handlers
 *       retain the address at which the listener was started.
 *
 * @tparam SupervisorT Supervisor exposing transport/socket aliases and supervise().
 * @tparam TransportT Transport accepted by this listener.
 */
template <typename SupervisorT, typename TransportT>
class basic_listener: private detail::wire_traits<typename SupervisorT::socket_type::protocol_type>{
public:
    using supervisor_type = SupervisorT;
    using transport_type  = TransportT;
    using channel_type    = typename supervisor_type::channel_type;
    using socket_type     = typename supervisor_type::socket_type;
    using wire_type       = typename socket_type::protocol_type;
    using wire_types      = detail::wire_types<wire_type>;
    using traits_type     = detail::wire_traits<wire_type>;
    using acceptor_type   = typename wire_types::acceptor_type;
    using endpoint_type   = typename channel_type::endpoint_type;
    using executor_type   = typename socket_type::executor_type;
    using strand_type     = boost::asio::strand<executor_type>;

    static_assert(std::is_same<transport_type, typename supervisor_type::transport_type>::value, "Listener and supervisor transports must match");
    static_assert(std::is_same<socket_type, typename wire_types::socket_type>::value, "Listener socket must match the socket produced by the acceptor");

    basic_listener(supervisor_type& supervisor): _strand(supervisor.io().get_executor()), _supervisor(supervisor), _endpoint(supervisor.channel().endpoint()), _acceptor(supervisor.io().get_executor()), _running(false) {}

    basic_listener(const basic_listener&) = delete;
    basic_listener& operator=(const basic_listener&) = delete;
    basic_listener(basic_listener&&) = default;
    basic_listener& operator=(basic_listener&&) = delete;

    /** @brief Open, bind, and begin the asynchronous accept loop. */
    void start() {
        start([](boost::system::error_code){});                                                    // Need to do something. At least Log Error. Suggest what else.
    }

    template <typename FunctionT>
    void start(FunctionT&& function) {
        boost::asio::post(_strand, [this, function = std::forward<FunctionT>(function)]() mutable {
            if(_running) return;
            _running = true;

            boost::system::error_code error;
            _acceptor.open(_endpoint.protocol(), error);
            if(!error) error = traits_type::prepare(_acceptor, _endpoint);                          // May go through transport which may use traits_type::prepare() internally
            if(!error) _acceptor.bind(_endpoint, error);
            if(!error) _acceptor.listen(boost::asio::socket_base::max_listen_connections, error);

            if(error) {
                _running = false;
                boost::system::error_code ignored = traits_type::cancel(_acceptor);                 // May go through transport which may use traits_type::cancel() internally
                (void)ignored;
                function(error);
                return;
            }

            function(error);
            UDHO_LOG_INFO("udho::net::listener", "started");
            accept();
        });
    }

    /** @brief Stop accepting new sockets without stopping the supervisor. */
    void stop(bool abort = false) {
        boost::asio::post(_strand, [this, abort] {
            if(!_running) return;
            _running = false;
            boost::system::error_code error = traits_type::cancel(_acceptor);                       // May go through transport which may use traits_type::cancel() internally
            (void)error;
            UDHO_LOG_INFO("udho::net::listener", "stopping");

            _supervisor.stop(abort);
        });
    }

private:
    void accept() {
        if(!_running) return;
        _acceptor.async_accept(boost::asio::bind_executor(_strand, [this](boost::system::error_code error, socket_type socket) mutable {
            if(!_running) return;

            accept();

            if(error) {
                UDHO_LOG_ERROR("udho::net::listener", "Failed to accept with error " + error.message());
                return;
            }

            _supervisor.supervise(std::move(socket));
        }));
    }

private:
    strand_type     _strand;
    supervisor_type& _supervisor;
    endpoint_type   _endpoint;
    acceptor_type   _acceptor;
    bool            _running;
};

/**
 * @brief Injection listener for Beast test streams.
 *
 * No endpoint or acceptor exists for transports::testing. submit() models a
 * successful acceptance and transfers the caller-created stream through the
 * same distinct listener/supervisor strand boundary as a network listener.
 * The object must outlive its queued handlers and may be moved only before
 * start(), as in the network specialization.
 */
template <typename SupervisorT>
class basic_listener<SupervisorT, transports::testing>{
public:
    using supervisor_type = SupervisorT;
    using transport_type  = transports::testing;
    using socket_type     = typename supervisor_type::socket_type;
    using executor_type   = typename supervisor_type::executor_type;
    using strand_type     = boost::asio::strand<executor_type>;

    basic_listener(supervisor_type& supervisor): _strand(supervisor.io().get_executor()), _supervisor(supervisor), _running(false) {}

    basic_listener(const basic_listener&) = delete;
    basic_listener& operator=(const basic_listener&) = delete;
    basic_listener(basic_listener&&) = default;
    basic_listener& operator=(basic_listener&&) = delete;

    void start() { start([](boost::system::error_code){}); }

    template <typename FunctionT>
    void start(FunctionT&& function) {
        boost::asio::post(_strand, [this, function = std::forward<FunctionT>(function)]() mutable {
            if(_running) return;
            _running = true;
            function(boost::system::error_code{});
        });
    }

    void stop(bool abort = false) {
        boost::asio::post(_strand, [this, abort] { 
            _running = false;
            _supervisor.stop(abort);
        });
    }

    void submit(socket_type&& socket) {
        boost::asio::post(_strand, [this, socket = std::move(socket)]() mutable {
            if(!_running) return;
            _supervisor.supervise(std::move(socket));
        });
    }

private:
    strand_type      _strand;
    supervisor_type& _supervisor;
    bool             _running;
};

/** @brief Construct a socket-only listener using its supervisor's I/O context. */
template <typename SupervisorT>
basic_listener<SupervisorT> listener(SupervisorT& supervisor) {
    return basic_listener<SupervisorT>(supervisor);
}

/** @brief Convenience overload matching the public listener factory spelling. */
// template <typename SupervisorT>
// basic_listener<SupervisorT> listener(SupervisorT& supervisor) {
//     return basic_listener<SupervisorT>(supervisor);
// }

}
}

#endif // UDHO_NET_LISTENER_H
