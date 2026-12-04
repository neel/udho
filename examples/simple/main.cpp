#include "urls.h"
#include <udho/www/www.h>
#include <udho/net/listener.h>
#include <udho/net/supervisor.h>
#include <udho/view/resources/resources.h>
#include <boost/filesystem/path.hpp>
#include "counter.h"

using framework_type = udho::www::framework<udho::www::http::stateless::rest>;

int main() {
    boost::asio::io_context io;

    udho::view::resources::store<> store;
    udho::pages::system::setup(store);
    store.assets().base("assets");

    const boost::filesystem::path assets = boost::filesystem::path(__FILE__).parent_path() / "assets";
    store["simple"] << udho::view::resources::asset::css("simple.css", assets / "css" / "simple.css")
                    << udho::view::resources::asset::js("hello.js", assets / "js" / "hello.js");
    store["cdn"]    << udho::view::resources::asset::remote::js("umbrella.js", "https://cdn.jsdelivr.net/npm/umbrellajs@3.3.3/umbrella.min.js");

    auto cstore    = udho::view::resources::lock(store);

    simple::actions::counter counter;

    udho::www::http::channel channel({boost::asio::ip::tcp::v4(), 9999});

    auto urls       = simple::urls(counter);
    auto router     = udho::url::router(std::move(urls), cstore.assets());
    auto framework  = framework_type::apply(std::move(router));
    auto runtime    = framework.runtime(cstore);
    auto supervisor = udho::net::supervisor(io, channel, runtime);
    auto listener   = udho::net::listener(supervisor);

    listener.start();

    io.run();

    return 0;
}
