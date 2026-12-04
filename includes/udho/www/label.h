#ifndef UDHO_WWW_LABEL_H
#define UDHO_WWW_LABEL_H

#include <udho/net/detail.h>
#include <udho/net/transport.h>
#include <udho/net/channel.h>
#include <udho/net/connection.h>

namespace udho {
namespace www {

/**
 * @brief Type-level label describing a www runtime configuration.
 *
 * A www label binds a stream type, a tag that selects the runtime sketch, and
 * optional extra components. The label is consumed by manifold runtime,
 * transition, terminal, and sketch specializations.
 *
 * @tparam TransportT Stream type used by the runtime.
 * @tparam Tag Tag selecting the www sketch.
 * @tparam ExtraComponents Components appended to the default www composition.
 *
 * @ingroup DoxyG_www
 */
template <typename TransportT, typename Tag, typename... ExtraComponents>
struct basic_label{
    using transport_type  = TransportT;
    using channel_type    = udho::net::channel<transport_type>;
    using connection_type = udho::net::connection<channel_type>;

    /**
     * @brief Produces a new label with additional components appended.
     *
     * @tparam X Component types to append to the label.
     */
    template <typename... X>
    using append = basic_label<TransportT, Tag, ExtraComponents..., X...>;
};

/**
 * @brief Default TCP www label.
 *
 * Uses the default TCP socket type selected by `udho::net::detail::wire_types`.
 *
 * @tparam Tag Tag selecting the www sketch.
 * @tparam ExtraComponents Components appended to the default www composition.
 *
 * @ingroup DoxyG_www
 */
template <typename Tag, typename... ExtraComponents>
using label = basic_label<udho::net::transports::http, Tag, ExtraComponents...>;

/**
 * @brief Test-stream www label.
 *
 * Uses `udho::net::transports::testing` as the transport type for tests.
 *
 * @tparam Tag Tag selecting the www sketch.
 * @tparam ExtraComponents Components appended to the default www composition.
 *
 * @ingroup DoxyG_www
 */
template <typename Tag, typename... ExtraComponents>
using test = basic_label<udho::net::transports::testing, Tag, ExtraComponents...>;

}
}

#endif // UDHO_WWW_LABEL_H
