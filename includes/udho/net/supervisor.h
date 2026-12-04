#ifndef UDHO_NET_SUPERVISOR_H
#define UDHO_NET_SUPERVISOR_H

#include <exception>
#include <iterator>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <boost/asio/bind_executor.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <boost/multi_index_container.hpp>
#include <boost/multi_index/mem_fun.hpp>
#include <boost/multi_index/ordered_index.hpp>
#include <boost/multi_index/tag.hpp>
#include <boost/system/error_code.hpp>
#include <udho/logging/macros.h>
#include <udho/net/connection.h>

namespace udho{
namespace net{

/**
 * @brief Owns accepted connections and introduces active connections to a runtime.
 *
 * Accepted sockets are transferred by a listener and posted onto this
 * supervisor's control strand. The supervisor constructs the final stream
 * through its channel, constructs the connection in stable storage, and starts
 * it in place.
 * A successfully started connection remains owned by the supervisor while the
 * runtime borrows its stream. A connection that fails to start is removed
 * immediately.
 *
 * @tparam RuntimeT Runtime type exposing `spawn(stream_type&)` and borrowing
 *         streams from successfully started connections.
 *
 * @note The supervisor and listener use distinct strands created from the same
 *       borrowed I/O context. The posted socket handoff keeps their state and
 *       handler queues independent.
 * @note The borrowed I/O context must outlive the supervisor, its listener, and
 *       all owned connections.
 * @note The supervisor must outlive queued lifecycle callbacks and remain
 *       alive until a graceful stop has drained all owned connections.
 * @note Moving is supported only before any lifecycle operation; queued
 *       handlers retain the address at which the supervisor was started.
 */
template <typename RuntimeT>
class basic_supervisor{
public:
    using runtime_type    = RuntimeT;
    using connection_type = typename runtime_type::connection_type;
    using channel_type    = typename connection_type::channel_type;
    using transport_type  = typename channel_type::transport_type;
    using endpoint_type   = typename channel_type::endpoint_type;
    using host_type       = typename channel_type::host_type;
    using port_type       = typename channel_type::port_type;
    using socket_type     = typename channel_type::socket_type;
    using stream_type     = typename channel_type::stream_type;
    using flow_type       = typename runtime_type::flow_type;
    using clock_type      = typename connection_type::clock_type;
    using time_point_type = typename connection_type::time_point_type;
    using executor_type   = typename connection_type::executor_type;
    using strand_type     = boost::asio::strand<executor_type>;
    using registry_type   = std::unordered_map<std::size_t, connection_type>;

    /** @brief Non-owning indexed view of a connection held by the registry. */
    class connection_index{
    public:
        connection_index(const registry_type& registry, std::size_t id): _registry(registry), _id(id) {}

        std::size_t id() const noexcept { return _id; }
        host_type host() const { return _registry.at(_id).remote_host(); }
        port_type port() const { return _registry.at(_id).remote_port(); }
        const endpoint_type& endpoint() const { return _registry.at(_id).remote(); }

    private:
        const registry_type& _registry;
        std::size_t              _id;
    };

    struct by_id{};
    struct by_host{};
    struct by_endpoint{};

    using collection_type = boost::multi_index_container<
        connection_index,
        boost::multi_index::indexed_by<
            boost::multi_index::ordered_unique<
                boost::multi_index::tag<by_id>,
                boost::multi_index::const_mem_fun<connection_index, std::size_t, &connection_index::id>
            >,
            boost::multi_index::ordered_non_unique<
                boost::multi_index::tag<by_host>,
                boost::multi_index::const_mem_fun<connection_index, host_type, &connection_index::host>
            >,
            boost::multi_index::ordered_non_unique<
                boost::multi_index::tag<by_endpoint>,
                boost::multi_index::const_mem_fun<connection_index, const endpoint_type&, &connection_index::endpoint>
            >
        >
    >;

    using host_index_type       = typename collection_type::template index<by_host>::type;
    using endpoint_index_type   = typename collection_type::template index<by_endpoint>::type;
    using host_range_type       = std::pair<typename host_index_type::const_iterator, typename host_index_type::const_iterator>;
    using endpoint_range_type   = std::pair<typename endpoint_index_type::const_iterator, typename endpoint_index_type::const_iterator>;

    static_assert(!std::is_same<host_type, endpoint_type>::value, "Connection host and endpoint types must differ");

    basic_supervisor(boost::asio::io_context& io, channel_type& channel, runtime_type& runtime): _io(io), _strand(io.get_executor()), _channel(channel), _runtime(runtime), _counter(1), _stopping(false), _stopped(false) {}

    basic_supervisor(const basic_supervisor&) = delete;
    basic_supervisor& operator=(const basic_supervisor&) = delete;
    basic_supervisor(basic_supervisor&&) = default;
    basic_supervisor& operator=(basic_supervisor&&) = delete;

    boost::asio::io_context& io() noexcept { return _io; }
    const boost::asio::io_context& io() const noexcept { return _io; }

    channel_type& channel() noexcept { return _channel; }
    const channel_type& channel() const noexcept { return _channel; }

    std::size_t count(const host_type& host) const {
        host_range_type range = index(host);
        return std::distance(range.first, range.second);
    }

    std::size_t count(const endpoint_type& endpoint) const {
        endpoint_range_type range = index(endpoint);
        return std::distance(range.first, range.second);
    }

    /** @brief Reject new connections and let all supervised connections retire naturally. */
    void stop(bool abort = false) {
        boost::asio::post(_strand, [this, abort] {
            if(_stopped || _stopping) return;

            _stopping = true;

            if(abort) { 
                _abort_all();
            }
            complete_stop();
        });
    }

    /**
     * @brief Transfer an accepted socket to this supervisor.
     * @param socket Accepted socket whose ownership is transferred immediately.
     */
    void supervise(socket_type&& socket) {
        time_point_type accepted = clock_type::now();
        boost::asio::post(_strand, [this, socket = std::move(socket), accepted = std::move(accepted)]() mutable {
            if(_stopping || _stopped) return;

            try {
                boost::system::error_code endpoint_error;
                endpoint_type remote = _channel.remote_endpoint(socket, endpoint_error);

                if(endpoint_error) {
                    UDHO_LOG_ERROR("udho::net::supervisor", "Failed to inspect remote endpoint with error " + endpoint_error.message());
                    return;
                }

                stream_type stream = _channel.stream(std::move(socket));
                std::size_t id = add(std::move(remote), accepted, std::move(stream));
                start(id);
            } catch(const std::exception& ex) {
                UDHO_LOG_ERROR("udho::net::supervisor", "Failed to supervise connection", udho::logging::params::exception(ex.what()));
            } catch(...) {
                UDHO_LOG_ERROR("udho::net::supervisor", "Unknown exception while supervising connection");
            }
        });
    }

private:
    void start(std::size_t id) {
        try {
            connection_type& connection = at(id);
            connection.async_start(boost::asio::bind_executor(_strand, [this, id](boost::system::error_code error) {
                if(error)   abort(id, error);
                else        ready(id);
            }));
        } catch(const std::out_of_range& ex) {
            UDHO_LOG_ERROR("udho::net::supervisor", "Failed to start non-existent connection " + std::to_string(id), udho::logging::params::exception(ex.what()));
            return;
        } catch(const std::exception& ex) {
            UDHO_LOG_ERROR("udho::net::supervisor", "Failed to start connection " + std::to_string(id), udho::logging::params::exception(ex.what()));
            abort(id, boost::asio::error::operation_aborted);
        } catch(...) {
            UDHO_LOG_ERROR("udho::net::supervisor", "Unknown exception while starting connection " + std::to_string(id));
            abort(id, boost::asio::error::operation_aborted);
        }
    }

    void ready(std::size_t id) {
        bool flow_spawned   = false;
        bool hook_attached  = false;
        std::size_t flow_id = 0;
        try{
            connection_type& connection = at(id);
            flow_type& flow = _runtime.spawn(connection);
            flow_spawned = true;
            flow_id = flow.id();
            flow.then([this, id](std::size_t) {
                boost::asio::post(_strand, [this, id] { terminate(id); });
            });
            hook_attached = true;
            flow.start();
        } catch(const std::exception& ex) {
            UDHO_LOG_ERROR("udho::net::supervisor", "Failed to initialize flow for connection " + std::to_string(id), udho::logging::params::exception(ex.what()));
            if(flow_spawned) {
                _runtime.dispose(flow_id);
            }
            if(!hook_attached) {
                abort(id, boost::asio::error::operation_aborted);
            }
            return;
        } catch(...) {
            UDHO_LOG_ERROR("udho::net::supervisor", "Unknown exception while initializing flow for connection " + std::to_string(id));
            if(flow_spawned) {
                _runtime.dispose(flow_id);
            }
            if(!hook_attached) {
                abort(id, boost::asio::error::operation_aborted);
            }
            return;
        }
    }

    void terminate(std::size_t id) {
        try {
            connection_type& connection = at(id);
            connection.async_terminate(boost::asio::bind_executor(_strand, [this, id](boost::system::error_code error) {
                if(error) UDHO_LOG_ERROR("udho::net::supervisor", "Connection " + std::to_string(id) + " terminated with error " + error.message());
                remove(id);
            }));
        } catch(const std::out_of_range& ex) {
            UDHO_LOG_ERROR("udho::net::supervisor", "Failed to terminate non-existent connection " + std::to_string(id), udho::logging::params::exception(ex.what()));
        } catch(const std::exception& ex) {
            UDHO_LOG_ERROR("udho::net::supervisor", "Failed to terminate connection " + std::to_string(id), udho::logging::params::exception(ex.what()));
            abort(id, boost::asio::error::operation_aborted);
        } catch(...) {
            UDHO_LOG_ERROR("udho::net::supervisor", "Unknown exception while terminating connection " + std::to_string(id));
            abort(id, boost::asio::error::operation_aborted);
        }
    }

    void abort(std::size_t id, boost::system::error_code error) {
        try {
            connection_type& connection = at(id);
            if(connection.state() != connection_state::error) {
                boost::system::error_code abort_error = connection.abort();
                if(!error) error = abort_error;
            }
        } catch(const std::out_of_range& ex) {
            UDHO_LOG_ERROR("udho::net::supervisor", "Failed to abort non-existent connection " + std::to_string(id) + " with error " + ex.what());
            return;
        }

        if(error) UDHO_LOG_ERROR("udho::net::supervisor", "Connection " + std::to_string(id) + " aborted with error " + error.message());
        else UDHO_LOG_ERROR("udho::net::supervisor", "Connection " + std::to_string(id) + " aborted");
        remove(id);
    }


    std::size_t add(endpoint_type endpoint, time_point_type accepted, stream_type&& stream) {
        const std::size_t id = _counter++;
        auto result = _registry.emplace(
            std::piecewise_construct,
            std::forward_as_tuple(id),
            std::forward_as_tuple(id, accepted, _channel, std::move(endpoint), std::move(stream))
        );
        if(!result.second) throw std::runtime_error("Failed to register duplicate connection " + std::to_string(id));

        try {
            auto indexed = _index.emplace(_registry, id);
            if(!indexed.second) throw std::runtime_error("Failed to index duplicate connection " + std::to_string(id));
        } catch(...) {
            _registry.erase(result.first);
            throw;
        }

        return id;
    }

    bool remove(std::size_t id) {
        auto connection = _registry.find(id);
        if(connection == _registry.end()) return false;

        auto& ids = _index.template get<by_id>();
        auto indexed = ids.find(id);
        if(indexed == ids.end()) throw std::logic_error("Connection registry and index are inconsistent");

        ids.erase(indexed);
        _registry.erase(connection);
        complete_stop();
        return true;
    }

    void _abort_all() {
        for(auto& item: _registry) {
            connection_type& connection = item.second;
            if(connection.state() != connection_state::closed && connection.state() != connection_state::error) {
                boost::system::error_code error = connection.abort();
                if(error) UDHO_LOG_ERROR("udho::net::supervisor", "Failed to abort connection " + std::to_string(item.first) + " during forced stop with error " + error.message());
            }
        }
    }

    void complete_stop() {
        if(_stopping && _registry.empty() && !_stopped) {
            _stopped = true;
            UDHO_LOG_INFO("udho::net::supervisor", "stopped");
        }
    }

    connection_type& at(std::size_t id) { return _registry.at(id); }
    const connection_type& at(std::size_t id) const { return _registry.at(id); }

    host_range_type index(const host_type& host) const { return _index.template get<by_host>().equal_range(host); }
    endpoint_range_type index(const endpoint_type& endpoint) const { return _index.template get<by_endpoint>().equal_range(endpoint); }

private:
    boost::asio::io_context& _io;
    strand_type      _strand;
    channel_type&    _channel;
    runtime_type&    _runtime;
    std::size_t      _counter;
    registry_type    _registry;
    collection_type  _index;
    bool             _stopping;
    bool             _stopped;
};

/** @brief Construct a connection supervisor while deducing its connection type. */
template <typename RuntimeT>
basic_supervisor<RuntimeT> supervisor(boost::asio::io_context& io, typename RuntimeT::channel_type& channel, RuntimeT& runtime) {
    return basic_supervisor<RuntimeT>(io, channel, runtime);
}

}
}

#endif // UDHO_NET_SUPERVISOR_H
