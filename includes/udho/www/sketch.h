#ifndef UDHO_WWW_SKETCH_H
#define UDHO_WWW_SKETCH_H

#include <udho/www/label.h>
#include <udho/www/tags.h>
#include <udho/manifold/order.h>
#include <udho/manifold/fwd.h>
#include <udho/www/components/handler.h>
#include <udho/www/components/connection.h>
#include <udho/www/components/pg.h>
#include <udho/www/components/protocol.h>
#include <udho/www/components/request.h>
#include <udho/www/components/navigator.h>
#include <udho/www/components/cookies.h>
#include <udho/www/components/resources.h>
#include <udho/www/components/session.h>

namespace udho {
namespace manifold {

// { sketches

/**
 * @brief Manifold sketch for a stateless/minimal www label.
 *
 * Defines the default component composition and evaluation order for a minimal
 * www application. The composition includes the typed handler, stream-neutral
 * connection, database placeholder, HTTP protocol component, request component, pretty navigator,
 * cookies component, resources component, and any extra components appended to
 * the label.
 *
 * @tparam TransportT Stream type used by the runtime.
 * @tparam Bridges View-data bridge types exposed through the resources component.
 * @tparam ExtraComponents Extra components appended to the label.
 *
 * @ingroup DoxyG_www
 */
template <typename TransportT, typename... Bridges, typename... ExtraComponents>
struct sketch<www::basic_label<TransportT, www::tags::minimal<Bridges...>, ExtraComponents...>>{
    // using www_type = www::basic_label<TransportT, www::tags::minimal<Bridges...>, ExtraComponents...>;

    using transport_type  = TransportT;
    using channel_type    = udho::net::channel<transport_type>;
    using connection_type = udho::net::connection<channel_type>;
    // using stream_type     = typename connection_type::stream_type;

    using composition_type = udho::manifold::composition<
        udho::www::components::basic_handler<connection_type>,
        udho::www::components::connection,
        udho::www::components::db::pg<>,
        udho::www::components::protocols::http<connection_type>,
        udho::www::components::request,
        udho::www::components::navigators::pretty,
        udho::www::components::cookies,
        udho::www::components::resources<Bridges...>,
        ExtraComponents...
    >;

    using order_type = udho::manifold::order<
        udho::www::feature::responder,
        udho::www::feature::header_reader,
        udho::www::feature::identifier,
        udho::www::feature::locator,
        udho::www::feature::cookie_load,
        udho::www::feature::session_load,
        udho::www::feature::body_reader,
        udho::www::feature::request_bind
    >;
};

/**
 * @brief Manifold sketch for a stateful www label.
 *
 * Defines the default component composition and evaluation order for a www
 * application with session support. Compared with the minimal sketch, this
 * composition adds `components::session<SessionStorageT, Mode>` before the
 * resources component.
 *
 * @tparam TransportT Stream type used by the runtime.
 * @tparam SessionStorageT Session storage backend type.
 * @tparam Mode Session persistence mode.
 * @tparam Bridges View-data bridge types exposed through the resources component.
 * @tparam ExtraComponents Extra components appended to the label.
 *
 * @ingroup DoxyG_www
 */
template <typename TransportT, typename SessionStorageT, udho::session::modes Mode, typename... Bridges, typename... ExtraComponents>
struct sketch<www::basic_label<TransportT, www::tags::statefulx<SessionStorageT, Mode, Bridges...>, ExtraComponents...>>{
    // using www_type = www::basic_label<TransportT, www::tags::statefulx<SessionStorageT, Mode, Bridges...>, ExtraComponents...>;


    using transport_type  = TransportT;
    using channel_type    = udho::net::channel<transport_type>;
    using connection_type = udho::net::connection<channel_type>;
    // using stream_type = typename connection_type::stream_type;

    using composition_type = udho::manifold::composition<
        udho::www::components::basic_handler<connection_type>,
        udho::www::components::connection,
        udho::www::components::db::pg<>,
        udho::www::components::protocols::http<connection_type>,
        udho::www::components::request,
        udho::www::components::navigators::pretty,
        udho::www::components::cookies,
        udho::www::components::session<SessionStorageT, Mode>,
        udho::www::components::resources<Bridges...>,
        ExtraComponents...
    >;

    using order_type = udho::manifold::order<
        udho::www::feature::responder,
        udho::www::feature::header_reader,
        udho::www::feature::identifier,
        udho::www::feature::locator,
        udho::www::feature::cookie_load,
        udho::www::feature::session_load,
        udho::www::feature::body_reader,
        udho::www::feature::request_bind
    >;
};

// } sketches


}
}

#endif // UDHO_WWW_SKETCH_H
