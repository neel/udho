#ifndef UDHO_WWW_COMPONENTS_HANDLER_H
#define UDHO_WWW_COMPONENTS_HANDLER_H

#include <map>
#include <mutex>
#include <functional>
#include <udho/logging/macros.h>
#include <udho/www/features.h>
#include <udho/www/response_registry.h>
#include <udho/net/ostream.h>
#include <udho/manifold/portal.h>

/** @addtogroup DoxyG_www_components
 *  @{
 */

namespace udho{
namespace www{

namespace components{

/**
 * @brief Flow-scoped registry of response streams and callbacks.
 *
 * This component stores one @ref responder per flow id. The responder owns an
 * @ref ostream_type bound to the flow connection and to user-provided completion and
 * exception callbacks.
 *
 * - responders are indexed by flow id;
 * - @ref add creates a responder the first time a flow id is seen;
 * - later calls to @ref add with the same flow id return the existing ostream
 *   instead of replacing the responder;
 * - connection-neutral completion state is borrowed from the runtime's
 *   @ref connection component.
 *
 * @tparam ConnectionT connection type associated with a flow.
 * @ingroup DoxyG_www_components
 */
template <typename ConnectionT>
struct basic_handler{
    using features = udho::manifold::features<udho::www::feature::responder>;
    static constexpr const char* name = "handler";
    using params      = udho::manifold::params<>;

    using connection_type   = ConnectionT;
    using ostream_type  = udho::net::basic_ostream<connection_type>;

    /**
     * @brief Response helper associated with a single flow.
     *
     * A responder wraps an @ref ostream_type and forwards write-completion and
     * error-completion to user-supplied callbacks.
     *
     * The responder is keyed by flow id in @ref basic_handler, so all requests
     * that are processed sequentially through the same flow reuse the same
     * responder entry while that flow remains alive.
     */
    struct responder{
        /// Callback invoked when the output operation finishes.
        using callback_type             = std::function<void (boost::system::error_code, std::size_t, bool)>;
        /// Callback invoked when the output connection reports an exception path.
        using exception_callback_type   = std::function<void (ostream_type&)>;

        /**
         * @brief Construct a responder for a flow connection.
         *
         * The internal output connection is initialized with internal hooks that
         * forward completion to @ref on_finish and exception handling to
         * @ref on_exception.
         *
         * @tparam FinishCallback Completion callback type.
         * @tparam ExceptionCallback Exception callback type.
         * @param connection connection associated with the flow.
         * @param callback Completion callback invoked after the wrapped ostream has been reset for possible reuse.
         * @param ex_callback Callback invoked on exception handling.
         * @warning The completion callback must not inspect state belonging to the
         *          completed response because that state has already been cleared.
         */
        template <typename FinishCallback, typename ExceptionCallback>
        responder(udho::www::response_registry& responses, std::size_t id, connection_type& connection, FinishCallback&& callback, ExceptionCallback&& ex_callback)
            : _responses(responses), _id(id), _ostream(connection,
                    std::bind(&responder::on_finish, this, std::placeholders::_1, std::placeholders::_2, std::placeholders::_3),
                    std::bind(&responder::on_exception, this, std::placeholders::_1)
                )
            , _callback(callback_type{std::move(callback)}), _ex_callback(exception_callback_type{std::move(ex_callback)})
        {}
        responder(const responder&) = delete;
        responder(responder&&) = delete;

        /**
         * @brief Access the output connection associated with this responder.
         * @return Reference to the wrapped output connection.
         */
        ostream_type& ostream() { return _ostream; }

        template <typename FinishCallback>
        void reset_callbacks(FinishCallback&& callback) {
            const std::lock_guard<std::mutex> lock(_mutex);
            _callback    = std::move(callback);
        }

        template <typename FinishCallback, typename ExceptionCallback>
        void reset_callbacks(FinishCallback&& callback, ExceptionCallback&& ex_callback) {
            const std::lock_guard<std::mutex> lock(_mutex);
            _callback    = std::move(callback);
            _ex_callback = std::move(ex_callback);
        }
    private:

        /**
         * @brief Internal completion hook.
         *
         * Forwards the completion result after the wrapped output connection has been
         * reset for possible reuse. No responder state is accessed after invoking
         * the callback.
         *
         * @param ec Completion status.
         * @param bytes_written Number of bytes reported as written.
         */
        void on_finish(boost::system::error_code ec, std::size_t bytes_written, bool migrate) {
            callback_type callback;
            {
                const std::lock_guard<std::mutex> lock(_mutex);
                callback = _callback;
            }

            _responses.complete(_id);
            callback(ec, bytes_written, migrate);
        }

        /**
         * @brief Internal exception hook.
         *
         * Forwards exception handling to the user-provided exception callback.
         *
         * @param ostream Output connection associated with this responder.
         */
        void on_exception(ostream_type& ostream){
            exception_callback_type callback;
            {
                const std::lock_guard<std::mutex> lock(_mutex);
                callback = _ex_callback;
            }
            callback(ostream);
        }
    private:
        udho::www::response_registry& _responses;
        std::size_t                    _id;
        std::mutex              _mutex;
        ostream_type            _ostream;
        callback_type           _callback;
        exception_callback_type _ex_callback;
    };

    /// Container storing responders indexed by flow id.
    using collection_type = std::map<std::size_t, responder>;

    /**
     * @brief Construct a typed handler borrowing connection-neutral response state.
     * @param responses Registry owned by the runtime's connection component.
     */
    explicit basic_handler(udho::www::response_registry& responses): _responses(responses) {}

    /**
     * @brief Get or create the responder connection for a flow.
     *
     * If a responder already exists for the given flow id, its callbacks are
     * refreshed and the existing output connection is returned.
     *
     * Otherwise, a new responder is created for that flow id and bound to the
     * supplied connection and callbacks.
     *
     * @tparam FinishCallback Completion callback type.
     * @tparam ExceptionCallback Exception callback type.
     * @param id Flow id.
     * @param connection connection associated with the flow.
     * @param callback Completion callback used when creating a new responder.
     * @param ex_callback Exception callback used when creating a new responder.
     * @return Reference to the output connection associated with @p id.
     */
    template <typename FinishCallback, typename ExceptionCallback>
    ostream_type& add(std::size_t id, connection_type& connection, FinishCallback&& callback, ExceptionCallback&& ex_callback){
        const std::lock_guard<std::mutex> lock(_mutex);

        auto responder_it = _responders.find(id);
        if(responder_it != _responders.end()) {
            assert(responder_it->first == id);
            responder_it->second.reset_callbacks(std::forward<FinishCallback>(callback), std::forward<ExceptionCallback>(ex_callback));
            return responder_it->second.ostream();
        }

        bool success = false;
        std::tie(responder_it, success) = _responders.emplace(std::piecewise_construct,
            std::forward_as_tuple(id),
            std::forward_as_tuple(_responses, id, connection, std::forward<FinishCallback>(callback), std::forward<ExceptionCallback>(ex_callback))
        );
        assert(success);
        assert(responder_it->first == id);
        try {
            _responses.attach(id);
        } catch(...) {
            _responders.erase(responder_it);
            throw;
        }
        return responder_it->second.ostream();
    }

    /**
     * @brief Access the responder associated with a flow id.
     *
     * @pre A responder for @p id must already exist.
     *
     * @param id Flow id.
     * @return Reference to the stored responder.
     */
    responder& responder(std::size_t id) {
        const std::lock_guard<std::mutex> lock(_mutex);

        auto responder_it = _responders.find(id);
        assert(responder_it != _responders.end());
        assert(responder_it->first == id);

        return responder_it->second;
    }

    /**
     * @brief Access the output connection associated with a flow id.
     *
     * @pre A responder for @p id must already exist.
     *
     * @param id Flow id.
     * @return Reference to the responder output connection.
     */
    ostream_type& ostream(std::size_t id) {
        return responder(id).ostream();
    }

    /**
     * @brief Returns whether a responder is registered for the flow id.
     * @param id Flow identifier.
     */
    bool exists(std::size_t id) const {
        const std::lock_guard<std::mutex> lock(_mutex);

        auto responder_it = _responders.find(id);
        return (responder_it != _responders.end());
    }

    /**
     * @brief Remove the responder associated with a flow.
     *
     * Erases and destroys the responder, its wrapped ostream, and its stored
     * callbacks.
     *
     * @param id Flow identifier.
     * @return true if a responder was removed; false if no responder existed.
     */
    bool remove(std::size_t id) {
        {
            const std::lock_guard<std::mutex> lock(_mutex);

            auto it = _responders.find(id);
            if(it == _responders.end()) return false;

            _responders.erase(it);
        }
        _responses.detach(id);
        return true;
    }

private:
    udho::www::response_registry& _responses;
    collection_type _responders;
    mutable std::mutex _mutex;
};

} // components
} // www

namespace manifold{

/**
 * @brief Removes the responder associated with a flow when that flow is destroyed.
 *
 * The facet is owned by the flow's stage-2 fabric. It retains the flow id
 * supplied during fabric construction and uses it to remove the corresponding
 * responder from the shared handler component during flow destruction.
 *
 * @tparam ConnectionT connection type associated with the handler component.
 * @ingroup DoxyG_www_components_facets
 */
template <typename ConnectionT>
struct facet<udho::www::components::basic_handler<ConnectionT>, udho::www::feature::responder>{
    using component_type = udho::www::components::basic_handler<ConnectionT>;
    using config_type    = udho::manifold::config<component_type>;

    facet(component_type& component, const config_type&, std::size_t id): _component(component), _id(id) {}

    template <typename... Facets, typename NextT, typename... Args>
    void operator()(const udho::manifold::journal<Facets...>&, NextT&& next, Args&&...) const {
        using result_type = typename udho::www::feature::responder::result;
        next.pass(result_type{_id});
    }

    ~facet() {  _component.remove(_id); }

private:
    component_type& _component;
    std::size_t     _id;
};

} // manifold
} // udho

/** @} */

#endif // UDHO_WWW_COMPONENTS_HANDLER_H
