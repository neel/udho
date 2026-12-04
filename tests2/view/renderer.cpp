#define CATCH_CONFIG_MAIN

#if WITH_CATCH_VERSION_2
#include <catch2/catch.hpp>
#else
#include <catch2/catch_all.hpp>
#endif

#include <cstdint>
#include <iterator>
#include <list>
#include <string>
#include <type_traits>
#include <utility>

#include <udho/manifold/composition.h>
#include <udho/manifold/configs_view.h>
#include <udho/manifold/context.h>
#include <udho/manifold/journal_view.h>

#include <udho/url/url.h>

#include <udho/view/bridges/lua.h>
#include <udho/view/data.h>
#include <udho/view/meta.h>
#include <udho/view/resources/lua.h>
#include <udho/view/resources/resource.h>
#include <udho/view/resources/store.h>
#include <udho/view/tmpl/layout/document.h>
#include <udho/view/tmpl/layout/layout.h>
#include <udho/view/tmpl/layout/placeholder.h>
#include <udho/view/tmpl/layout/presenter.h>
#include <udho/view/tmpl/layout/renderer.h>

#include <udho/www/components/handler.h>
#include <udho/www/context.h>
#include <udho/www/components/resources.h>
#include <udho/www/components/routing.h>

#include <boost/beast/http/parser.hpp>
#include <boost/beast/http/string_body.hpp>

namespace {

static char template_mapped[] = R"TEMPLATE(
<?! vars('d', 'ctx') ?>
<span class="mapped-view"><?= d.value ?>:<?= d.ordinal ?></span>
)TEMPLATE";

static char template_explicit[] = R"TEMPLATE(
<?! vars('d', 'ctx') ?>
<span class="explicit-view"><?= d.value ?>:<?= d.ordinal ?></span>
)TEMPLATE";

static char template_assets[] = R"TEMPLATE(
<?! vars('d', 'ctx') include.js("renderer", "external.js") include.css("renderer", "external.css") embed.js("renderer", "embedded.js") embed.css("renderer", "embedded.css") ?>
<span class="asset-view"><?= d.value ?></span>
)TEMPLATE";

static char template_nested[] = R"TEMPLATE(
<?! vars('d', 'ctx') ?>
<? for i = 1, 2 do ?>
<?= ctx:view("renderer", "assets"):render(d) ?>
<? end ?>
)TEMPLATE";

static char template_grandparent[] = R"TEMPLATE(
<?! vars('d', 'ctx') ?>
<?= ctx:view("renderer", "nested"):render(d) ?>
)TEMPLATE";

static char template_unused[] = R"TEMPLATE(
<?! vars('d', 'ctx') ?>
<? local unused = ctx:view("renderer", "assets") ?>
<span class="unused-view"><?= d.value ?></span>
)TEMPLATE";

static char template_failure[] = R"TEMPLATE(
<?! vars('d', 'ctx') ?>
<?= ctx:view("renderer", "assets"):render(d) ?>
<? error("parent render failed") ?>
)TEMPLATE";

static char template_recursive[] = R"TEMPLATE(
<?! vars('d', 'ctx') include.css("renderer", "external.css") ?>
<? if d.ordinal > 0 then ?>
<?= ctx:view("renderer", "recursive"):render({value = d.value, ordinal = d.ordinal - 1}) ?>
<? else ?>
<span class="recursive-view"><?= d.value ?></span>
<? end ?>
)TEMPLATE";

static char external_js[] = "window.rendererExternal = true;";
static char embedded_js[] = "window.rendererEmbedded = true;";
static char external_css[] = ".renderer-external { display: block; }";
static char embedded_css[] = ".renderer-embedded { display: inline; }";

struct renderer_data {
    std::string value;
    std::uint32_t ordinal;

    friend auto metatype(udho::view::data::type<renderer_data>) {
        using namespace udho::view::data;

        return assoc("renderer_data"),
               cvar("value", &renderer_data::value),
               cvar("ordinal", &renderer_data::ordinal);
    }
};

using namespace udho::www::components;
using namespace udho::manifold;

using stream_type = udho::net::connections::testing;
using handler_type = basic_handler<stream_type>;

void unused_route(udho::www::context<> context) {
    context << "unused";
    context.finish();
}

} // namespace

TEST_CASE("View layout renderer", "[view][layout][renderer]") {
    boost::asio::io_context io;

    udho::view::data::bridges::lua lua;
    lua.init();
    lua.bind(udho::view::data::type<renderer_data>{});

    udho::view::resources::store<udho::view::data::bridges::lua> resource_store{lua};

    resource_store["renderer"]
        << udho::view::resources::lua{"mapped",            std::begin(template_mapped),   std::end(template_mapped)}
        << udho::view::resources::lua{"explicit",          std::begin(template_explicit), std::end(template_explicit)}
        << udho::view::resources::lua{"assets",            std::begin(template_assets),   std::end(template_assets)}
        << udho::view::resources::lua{"nested",            std::begin(template_nested), std::end(template_nested)}
        << udho::view::resources::lua{"grandparent",       std::begin(template_grandparent), std::end(template_grandparent)}
        << udho::view::resources::lua{"unused",            std::begin(template_unused), std::end(template_unused)}
        << udho::view::resources::lua{"failure",           std::begin(template_failure), std::end(template_failure)}
        << udho::view::resources::lua{"recursive",         std::begin(template_recursive), std::end(template_recursive)}
        << udho::view::resources::asset::js("external.js",  std::begin(external_js),      std::end(external_js))
        << udho::view::resources::asset::js("embedded.js",  std::begin(embedded_js),      std::end(embedded_js))
        << udho::view::resources::asset::css("external.css", std::begin(external_css),    std::end(external_css))
        << udho::view::resources::asset::css("embedded.css", std::begin(embedded_css),    std::end(embedded_css));

    resource_store.assets().base("assets");
    resource_store.lock();

    udho::view::resources::const_store<udho::view::data::bridges::lua>
        resource_store_proxy{resource_store};

    using namespace udho::hazo::string::literals;

    auto router = udho::url::router(
        udho::url::root(
            udho::url::slot("unused"_h, &unused_route)
                << udho::url::home(udho::url::verb::get)
            | udho::url::slot("unused_second"_h, &unused_route)
                << udho::url::fixed(udho::url::verb::get, "/unused")),
        resource_store_proxy.assets());

    auto connection_component = udho::www::components::connection(router.table().summary());
    auto handler_component    = udho::www::components::basic_handler<stream_type>(connection_component.responses());
    auto routing_component    = udho::www::components::routing(std::move(router));
    auto resource_component   = udho::www::components::resources(resource_store_proxy);

    using composition_type = udho::manifold::composition<
        std::decay_t<decltype(handler_component)>,
        std::decay_t<decltype(connection_component)>,
        std::decay_t<decltype(routing_component)>,
        std::decay_t<decltype(resource_component)>
    >;
    using configs_type = typename composition_type::configs_type;
    using journal_type = typename udho::manifold::detail::get_journal_for_full_fabric<composition_type>::type;

    auto composition = composition_type::compose(handler_component, connection_component, routing_component, resource_component);

    configs_type configs;
    journal_type journal;
    auto portal = udho::manifold::portal(composition, configs, journal);

    udho::net::channels::testing channel;
    udho::net::connections::testing connection(io, channel);
    auto& stream_out = connection.out();

    udho::net::ostreams::testing stream(
        connection,
        [&](boost::system::error_code ec, std::size_t, bool) {
            CHECK_FALSE(ec);
        },
        [&](udho::net::ostreams::testing& output) {
            output.finish();
        });

    stream.prepare();
    auto context = udho::manifold::basic_context(stream, portal, 0);

    namespace layout = udho::view::tmpl::layout;
    namespace placeholders = udho::view::tmpl::layout::placeholders;

    auto response_body = [&]() {
        io.run();

        const std::string output = stream_out.str();
        CAPTURE(output);

        boost::beast::http::response_parser<boost::beast::http::string_body> parser;
        parser.eager(true);

        boost::beast::error_code error;
        parser.put(boost::asio::buffer(output), error);

        CHECK_FALSE(error);
        CHECK(parser.is_done());

        boost::beast::http::response<boost::beast::http::string_body> response =
            parser.release();
        return response.body();
    };

    auto occurrences = [](const std::string& body, const std::string& text) {
        std::size_t count = 0;
        for (std::size_t pos = body.find(text); pos != std::string::npos;
             pos = body.find(text, pos + text.size())) {
            ++count;
        }
        return count;
    };

    auto check_child_assets = [&](const std::string& body) {
        CHECK(occurrences(body, "src=\"/assets/renderer/external.js\"") == 1);
        CHECK(occurrences(body, "href=\"/assets/renderer/external.css\"") == 1);
        CHECK(occurrences(body, "window.rendererEmbedded = true;") == 1);
        CHECK(occurrences(body, ".renderer-embedded { display: inline; }") == 1);
    };

    SECTION("Single-valued and multi-valued renderers expose the same render interface") {
        auto page = layout::create<layout::placeholders::standard>(context);

        auto single = page[placeholders::central];
        auto multiple = page[placeholders::left];

        using single_renderer = decltype(single);
        using multiple_renderer = decltype(multiple);

        static_assert(std::is_same_v<
                      decltype(std::declval<single_renderer&>().render(
                          std::declval<renderer_data>())),
                      single_renderer&>);
        static_assert(std::is_same_v<
                      decltype(std::declval<single_renderer&>().render(
                          std::declval<const std::string&>(),
                          std::declval<renderer_data>())),
                      single_renderer&>);

        static_assert(std::is_same_v<
                      decltype(std::declval<multiple_renderer&>().render(
                          std::declval<renderer_data>())),
                      multiple_renderer&>);
        static_assert(std::is_same_v<
                      decltype(std::declval<multiple_renderer&>().render(
                          std::declval<const std::string&>(),
                          std::declval<renderer_data>())),
                      multiple_renderer&>);

        CHECK_FALSE(single.exists());
        CHECK_FALSE(multiple.exists());

        single = "interface";
        page();

        CHECK(response_body().find("<body>interface</body>")
              != std::string::npos);
    }

    SECTION("A mapped view assigns rendered output to a single-valued placeholder") {
        auto page = layout::create<layout::placeholders::standard>(context);

        page.properties(placeholders::central).view("lua://renderer/mapped");

        auto central = page[placeholders::central];
        renderer_data data{"single", 1};

        central = data;

        CHECK(central.exists());
        CHECK(central.count() == 1);

        page();
        const std::string body = response_body();

        CHECK(body.find("<span class=\"mapped-view\">single:1</span>")
              != std::string::npos);
    }

    SECTION("A mapped view appends rendered output to a multi-valued placeholder") {
        auto page = layout::create<layout::placeholders::standard>(context);

        page.properties(placeholders::left).view("lua://renderer/mapped");

        auto left = page[placeholders::left];
        left.render(renderer_data{"first", 1});
        left += renderer_data{"second", 2};

        CHECK(left.exists());
        CHECK(left.count() == 2);

        page();
        const std::string body = response_body();

        const std::size_t first =
            body.find("<span class=\"mapped-view\">first:1</span>");
        const std::size_t second =
            body.find("<span class=\"mapped-view\">second:2</span>");

        REQUIRE(first != std::string::npos);
        REQUIRE(second != std::string::npos);
        CHECK(first < second);
    }

    SECTION("An explicit view address renders a single value without storing a mapping") {
        auto page = layout::create<layout::placeholders::standard>(context);

        CHECK(page.properties(placeholders::central).view().empty());

        auto central = page[placeholders::central];
        central.render(
            "lua://renderer/explicit", renderer_data{"single-explicit", 3});

        CHECK(page.properties(placeholders::central).view().empty());
        CHECK(central.exists());
        CHECK(central.count() == 1);

        page();
        const std::string body = response_body();

        CHECK(body.find(
                  "<span class=\"explicit-view\">single-explicit:3</span>")
              != std::string::npos);
    }

    SECTION("An explicit view address appends multiple rendered values") {
        auto page = layout::create<layout::placeholders::standard>(context);

        CHECK(page.properties(placeholders::right).view().empty());

        auto right = page[placeholders::right];
        right.render(
                 "lua://renderer/explicit", renderer_data{"first-explicit", 4})
            .render(
                 "lua://renderer/explicit", renderer_data{"second-explicit", 5});

        CHECK(page.properties(placeholders::right).view().empty());
        CHECK(right.exists());
        CHECK(right.count() == 2);

        page();
        const std::string body = response_body();

        const std::size_t first = body.find(
            "<span class=\"explicit-view\">first-explicit:4</span>");
        const std::size_t second = body.find(
            "<span class=\"explicit-view\">second-explicit:5</span>");

        REQUIRE(first != std::string::npos);
        REQUIRE(second != std::string::npos);
        CHECK(first < second);
    }

    SECTION("An explicit view address overrides the configured mapping for that render") {
        auto page = layout::create<layout::placeholders::standard>(context);

        page.properties(placeholders::central).view("lua://renderer/mapped");

        auto central = page[placeholders::central];
        central.render(
            "lua://renderer/explicit", renderer_data{"override", 6});

        CHECK(page.properties(placeholders::central).view()
              == "lua://renderer/mapped");

        page();
        const std::string body = response_body();

        CHECK(body.find("<span class=\"explicit-view\">override:6</span>")
              != std::string::npos);
        CHECK(body.find("<span class=\"mapped-view\">override:6</span>")
              == std::string::npos);
    }

    SECTION("Assets requested by a rendered view are forwarded to the layout") {
        auto page = layout::create<layout::placeholders::standard>(context);

        page.properties(placeholders::central).view("lua://renderer/assets");
        page[placeholders::central] = renderer_data{"assets", 7};

        page();
        const std::string body = response_body();

        CHECK(body.find("<span class=\"asset-view\">assets</span>")
              != std::string::npos);

        CHECK(body.find("src=\"/assets/renderer/external.js\"")
              != std::string::npos);
        CHECK(body.find("href=\"/assets/renderer/external.css\"")
              != std::string::npos);

        CHECK(body.find("window.rendererEmbedded = true;")
              != std::string::npos);
        CHECK(body.find(".renderer-embedded { display: inline; }")
              != std::string::npos);
    }

    SECTION("Grandchild assets reach a single-valued layout and repeated children are deduplicated") {
        auto page = layout::create<layout::placeholders::standard>(context);
        page.properties(placeholders::central).view("lua://renderer/grandparent");
        page[placeholders::central] = renderer_data{"grandchild", 8};

        page();
        const std::string body = response_body();

        CHECK(occurrences(body, "<span class=\"asset-view\">grandchild</span>") == 2);
        check_child_assets(body);
    }

    SECTION("Nested assets reach a multi-valued layout across separate render calls") {
        auto page = layout::create<layout::placeholders::standard>(context);
        page.properties(placeholders::left).view("lua://renderer/nested");
        page[placeholders::left] += renderer_data{"first-child", 9};
        page[placeholders::left] += renderer_data{"second-child", 10};

        page();
        const std::string body = response_body();

        CHECK(occurrences(body, "<span class=\"asset-view\">first-child</span>") == 2);
        CHECK(occurrences(body, "<span class=\"asset-view\">second-child</span>") == 2);
        check_child_assets(body);
    }

    SECTION("Creating a child view proxy without rendering it does not select its assets") {
        auto page = layout::create<layout::placeholders::standard>(context);
        page[placeholders::central].render("lua://renderer/unused", renderer_data{"unused", 11});

        page();
        const std::string body = response_body();

        CHECK(body.find("<span class=\"unused-view\">unused</span>") != std::string::npos);
        CHECK(body.find("href=\"/assets/renderer/external.css\"") == std::string::npos);
        CHECK(body.find("src=\"/assets/renderer/external.js\"") == std::string::npos);
    }

    SECTION("A failed parent render does not add completed child assets to the layout") {
        auto page = layout::create<layout::placeholders::standard>(context);
        auto central = page[placeholders::central];

        CHECK_THROWS_AS(
            central.render("lua://renderer/failure", renderer_data{"discarded", 12}),
            udho::view::data::bridges::rendering_error);
        CHECK_FALSE(central.exists());

        central.render("lua://renderer/mapped", renderer_data{"recovered", 13});
        page();
        const std::string body = response_body();

        CHECK(body.find("<span class=\"mapped-view\">recovered:13</span>") != std::string::npos);
        CHECK(body.find("href=\"/assets/renderer/external.css\"") == std::string::npos);
        CHECK(body.find("window.rendererEmbedded = true;") == std::string::npos);
    }

    SECTION("Tracked rendering permits finite recursive calls and deduplicates their assets") {
        auto page = layout::create<layout::placeholders::standard>(context);
        auto central = page[placeholders::central];

        central.render("lua://renderer/recursive", renderer_data{"recursive", 2});

        page();
        const std::string body = response_body();

        CHECK(occurrences(body, "<span class=\"recursive-view\">recursive</span>") == 1);
        CHECK(occurrences(body, "href=\"/assets/renderer/external.css\"") == 1);
    }

    SECTION("Tracking context copies share the original context and retain every executed view") {
        std::list<std::string> views;
        udho::view::tracking_context vc(context, views);
        auto copied = vc;

        static_assert(std::is_copy_constructible_v<decltype(vc)>);
        CHECK(&copied.context() == &context);
        CHECK(&copied.views() == &views);

        auto result = resource_store_proxy.render(
            "lua://renderer/nested", renderer_data{"copied", 14}, copied);
        CHECK(occurrences(result.str(), "<span class=\"asset-view\">copied</span>") == 2);

        result = resource_store_proxy.render(
            "lua://renderer/recursive", renderer_data{"recursive-copy", 2}, vc);
        CHECK(result.str().find("<span class=\"recursive-view\">recursive-copy</span>") != std::string::npos);

        CHECK((views == std::list<std::string>{
            "lua://renderer/nested",
            "lua://renderer/assets",
            "lua://renderer/assets",
            "lua://renderer/recursive",
            "lua://renderer/recursive",
            "lua://renderer/recursive"
        }));
    }

    SECTION("A fresh layout does not inherit assets from a previous use of the Lua state") {
        auto previous = layout::create<layout::placeholders::standard>(context);
        previous[placeholders::central].render("lua://renderer/nested", renderer_data{"previous", 15});

        auto page = layout::create<layout::placeholders::standard>(context);
        page[placeholders::central].render("lua://renderer/mapped", renderer_data{"fresh", 16});
        page();
        const std::string body = response_body();

        CHECK(body.find("<span class=\"mapped-view\">fresh:16</span>") != std::string::npos);
        CHECK(body.find("href=\"/assets/renderer/external.css\"") == std::string::npos);
        CHECK(body.find("window.rendererEmbedded = true;") == std::string::npos);
    }

    SECTION("A regular context still renders directly without collecting views") {
        auto result = resource_store_proxy.render(
            "lua://renderer/recursive", renderer_data{"regular", 2}, context);

        CHECK(result.str().find("<span class=\"recursive-view\">regular</span>") != std::string::npos);

        auto page = layout::create<layout::placeholders::standard>(context);
        page[placeholders::central].render("lua://renderer/nested", renderer_data{"tracked", 17});

        // Registering the tracking context must not replace the regular context's Lua binding.
        result = resource_store_proxy.render(
            "lua://renderer/recursive", renderer_data{"regular-again", 1}, context);
        CHECK(result.str().find("<span class=\"recursive-view\">regular-again</span>") != std::string::npos);

        page();
        check_child_assets(response_body());
    }
}
