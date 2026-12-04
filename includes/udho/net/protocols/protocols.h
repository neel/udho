#ifndef UDHO_NET_PROTOCOL_PROTOCOLS_H
#define UDHO_NET_PROTOCOL_PROTOCOLS_H

#include <udho/net/protocols/http.h>
#include <udho/net/protocols/scgi.h>

namespace udho{
namespace net{
namespace protocols{

/** @addtogroup DoxyG_net
 *  @{
 */

template <typename ConnectionT>
struct http{
    using reader = h11::reader<ConnectionT>;
    using writer = h11::writer<ConnectionT>;
};

template <typename ConnectionT>
struct scgi{
    using reader = scgi_reader<ConnectionT>;
    using writer = h11::writer<ConnectionT>;
};

template <typename ConnectionT>
struct scgi2{
    using reader = scgi_reader2<ConnectionT>;
    using writer = h11::writer<ConnectionT>;
};


/** @} */

}
}
}

#endif // UDHO_NET_PROTOCOL_PROTOCOLS_H
