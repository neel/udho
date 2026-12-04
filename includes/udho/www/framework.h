#ifndef UDHO_WWW_FRAMEWORK_H
#define UDHO_WWW_FRAMEWORK_H

#include <udho/www/components/handler.h>
#include <udho/www/components/connection.h>
#include <udho/www/components/routing.h>
#include <udho/www/label.h>
#include <udho/manifold/runtime.h>
#include <udho/www/sketch.h>
#include <udho/net/channel.h>

namespace udho{
namespace www{

/**
 * @brief Helper object that owns routing, connection, and handler components before runtime creation.
 *
 * `runtime_generator` is returned by `framework::apply(router)`. It stores the
 * routing component built from the router, a stream-neutral connection, and a
 * typed handler borrowing the connection's response registry. Calling
 * `runtime()` creates the final manifold runtime with these components plus any
 * user-supplied components.
 *
 * @tparam Label Base www label.
 * @tparam ProfileT Stream type used by the runtime.
 * @tparam RouterT Router type used by the routing component.
 *
 * @ingroup DoxyG_www
 */
template <typename Label, typename RouterT>
struct runtime_generator{
    using router_type     = RouterT;
    using transport_type  = typename Label::transport_type;
    using channel_type    = udho::net::channel<transport_type>;
    using connection_type = udho::net::connection<channel_type>;
    using connection_component_type = udho::www::components::connection;
    using handler_type    = udho::www::components::basic_handler<connection_type>;
    using routing_type    = udho::www::components::routing<router_type>;
    using rlabel_type     = typename Label::template append<routing_type>;
    using runtime_type    = udho::manifold::basic_runtime<rlabel_type, channel_type>;

    runtime_generator() = delete;
    runtime_generator(const runtime_generator&) = delete;

    /**
     * @brief Constructs a runtime generator from a router.
     *
     * The router is moved into the routing component. The connection owns the
     * response registry initialized from `router.summary()`, and the typed
     * handler borrows that registry.
     *
     * @param router Router object to move into the generator.
     */
    runtime_generator(RouterT&& router)
        : _connection(router.summary()), _handler(_connection.responses()), _routing(std::move(router))
    {}

    /**
     * @brief Creates the manifold runtime.
     *
     * The runtime is created with routing, handler, and connection components,
     * plus any additional components supplied by the caller.
     *
     * @tparam Components Additional component argument types.
     * @param components Additional runtime component arguments.
     * @return Runtime object for the www label extended with the routing component.
     */
    template <typename... Components>
    runtime_type runtime(Components&&... components) {
        return runtime_type(_routing, _handler, _connection, std::forward<Components>(components)...);
    }

    /**
     * @brief Creates the manifold runtime.
     *
     * This overload expects the first parameter to be a const_store, from which it creates
     * a resources component which is passed to the other overload.
     * The runtime is created with routing, handler, connection, and resources
     * components, plus any additional components supplied by the caller.
     *
     * @tparam Bridges... View bridges
     * @tparam Components... Additional component argument types.
     * @param cstore const store
     * @param components... Additional runtime component arguments.
     * @return Runtime object for the www label extended with the routing component.
     */
    template <typename... Bridges, typename... Components>
    runtime_type runtime(udho::view::resources::const_store<Bridges...>& cstore, Components&&... components) {
        auto resources = udho::www::components::resources(cstore);
        return runtime(std::move(resources), std::forward<Components>(components)...);
    }

    /**
     * @brief Gets the router stored inside the routing component.
     *
     * @return Const reference to the router.
     */
    const router_type& router() const { return _routing.router(); }

private:
    connection_component_type _connection;
    handler_type _handler;
    routing_type _routing;
};


template <typename LabelT>
struct framework;

/**
 * @brief Framework front-end for constructing a www runtime from a router.
 *
 * @tparam LabelT www label type.
 *
 * @ingroup DoxyG_www
 */
template <typename TransportT, typename Tag, typename... ExtraComponents>
struct framework<www::basic_label<TransportT, Tag, ExtraComponents...>>  {
    using transport_type = TransportT;
    using label_type     = www::basic_label<transport_type, Tag, ExtraComponents...>;
    // using endpoint_type = typename ProfileT::endpoint_type;

    /**
     * @brief Applies a router and returns a runtime generator.
     *
     * The returned generator can be used to construct the actual runtime after optional
     * user components are supplied.
     *
     * @tparam RoutingTableT Routing table type stored by the router.
     * @param router Router object to move into the framework.
     * @return Runtime generator owning routing and handler components.
     */
    template <typename RoutingTableT>
    static runtime_generator<label_type, udho::url::basic_router<RoutingTableT>> apply(udho::url::basic_router<RoutingTableT>&& router) {
        using router_type            = udho::url::basic_router<RoutingTableT>;
        using runtime_generator_type = runtime_generator<label_type, router_type>;

        return runtime_generator_type(std::forward<router_type>(router));
    }

};


}
}

#endif // UDHO_WWW_FRAMEWORK_H
