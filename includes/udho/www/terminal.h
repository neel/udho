#ifndef UDHO_WWW_TERMINAL_H
#define UDHO_WWW_TERMINAL_H

#include <cstdint>
#include <system_error>
#include <udho/manifold/terminal.h>
#include <udho/www/label.h>
#include <udho/www/components/handler.h>
#include <udho/exceptions/exceptions.h>
#include <udho/www/pages.h>
#include <udho/logging/macros.h>
#include <boost/exception/diagnostic_information.hpp>
#include <cpptrace/cpptrace.hpp>
#include <boost/beast/http/rfc7230.hpp>

namespace udho {
namespace manifold {

// { terminal

/**
 * @brief Error-page type policy for a www runtime label.
 *
 * Maps a label to the page types used for rendering server and client errors.
 * Specialize this template to customize error-page rendering for a particular
 * label.
 *
 * @tparam Label www label type.
 *
 * @ingroup DoxyG_www
 */
template <typename Label>
struct error{
    /**
     * @brief Server-error page template used by the label.
     *
     * @tparam OstreamT Output stream type used by the error page.
     */
    template <typename OstreamT>
    using server_error = udho::www::pages::server_error<OstreamT>;

    /**
     * @brief Client-error page template used by the label.
     *
     * @tparam ContextT Request context type used by the error page.
     */
    template <typename ContextT>
    using client_error = udho::www::pages::client_error<ContextT>;
};


/**
 * @brief www terminal policy for HTTP connection flow handling.
 *
 * This terminal specialization keeps successful flows alive for the next
 * request, renders HTTP/client/server error pages, aborts flows on stream-end
 * or cancellation, and routes user-code exceptions through the active response
 * stream.
 *
 * @tparam StreamT Stream type used by the runtime.
 * @tparam Tag www label tag.
 * @tparam ExtraComponents Extra components appended to the www label.
 *
 * @ingroup DoxyG_www
 */
template <typename TransportT, typename Tag, typename... ExtraComponents>
struct basic_terminal<www::basic_label<TransportT, Tag, ExtraComponents...>, udho::net::channel<TransportT>> {
    using label_type        = www::basic_label<TransportT, Tag, ExtraComponents...>;
    using transport_type    = TransportT;
    using channel_type      = udho::net::channel<transport_type>;
    using connection_type   = udho::net::connection<channel_type>;
    using ostream_type      = udho::net::basic_ostream<connection_type>;
    using runtime_type      = basic_runtime<label_type, channel_type>;
    using handler_type      = udho::www::components::basic_handler<connection_type>;
    using flow_type         = typename runtime_type::flow_type;
    using composition_type  = typename runtime_type::composition_type;
    using journal_type      = typename flow_type::journal_type;
    using configs_type      = typename runtime_type::configs_type;
    using portal_type       = typename udho::manifold::detail::get_portal_type<composition_type>::type;
    using context_type      = typename udho::manifold::detail::get_context_for_portal<portal_type>::type;
    using trace_type        = udho::exceptions::captured::trace_type;
    using pages_type        = error<label_type>;

    template <typename OstreamT>
    using server_error = typename pages_type::template server_error<OstreamT>;

    template <typename ContextT>
    using client_error = typename pages_type::template client_error<ContextT>;

    basic_terminal() = delete;
    basic_terminal(const basic_terminal&) = delete;

    /**
     * @brief Constructs a terminal bound to runtime state.
     *
     * The terminal stores references to the runtime composition, configs, and
     * current journal. These references are used while handling re-entry and
     * errors.
     *
     * @param composition Runtime component composition.
     * @param configs Runtime configuration collection.
     * @param journal Journal associated with the current flow.
     *
     * @warning The referenced objects must outlive the terminal.
     */
    basic_terminal(composition_type& composition, configs_type& configs, const journal_type& journal)
        : _composition(composition), _configs(configs), _journal(journal) {}

    basic_terminal(basic_terminal&&) = delete;

    /**
     * @brief reenter is synchronously called after successful evaluation of all facet pipelines in all stages
     *        to determine whether to process next request or abort.
     * @param connection
     * @return bool
     * @note Call originates from basic_flow<LabelT, StreamT>::reenter()
     */
    bool reenter(connection_type& connection) {
        if(!_journal.template ready<udho::www::feature::header_reader>()) {
            return false;
        }

        const udho::www::feature::header_reader::result& request = _journal.template first_of<udho::www::feature::header_reader>();
        boost::beast::http::token_list tokens{request[boost::beast::http::field::connection]};

        if(request.version() < 11) {
            return tokens.exists("keep-alive");
        }

        return !tokens.exists("close");
    }

    /**
     * @brief prepare's the flow for reentry in both success and failure circumstances
     * @param connection
     * @param args
     */
    template <typename... Args>
    void prepare(connection_type& connection, Args&&... args) { }

    /**
     * @brief error function is called to handle the error situation occurred during evaluation of some facet.
     *
     * This function asynchronously determines the either of the following two pathways
     *
     * 1. flow.restart() respond, reset and process the next request in the same socket
     * 2. flow.abort()   remove the flow, terminate the socket
     *
     * @param success
     * @param flow
     * @param connection
     * @param args
     * @pre flow is owned by runtime and outlives the invocation of this callback
     * @post flow either restarts or aborts
     * @note Call originate from basic_flow<LabelT, StreamT>::error which originates from failure handler
     *       passed to facet triggered by calling next.fail(...)
     */
    template <typename... Args>
    void internal_error(udho::manifold::evaluation_result success, flow_type& flow, connection_type& connection, Args&&... args){
        namespace p = udho::logging::params;

        if(!success.has_exception()){
            assert(!success.success());
            UDHO_LOG_ERROR("www::terminal", "Pipeline evaluation failed without an exception", p::flow_id(flow.id()), p::socket_id(connection.native_handle()));
            std::runtime_error unknown_error{"Unknown error"};
            handle_error(flow, unknown_error, success.capex().trace(), connection, std::forward<Args>(args)...);
            return;
        }

        assert(success.has_exception());

        try{
            success.rethrow();
        } catch(const udho::http::error& error) {
            const auto level = error.status_class() == boost::beast::http::status_class::server_error ? udho::logging::severity::error : udho::logging::severity::warning;
            UDHO_LOG(level, "www::terminal", "HTTP error while evaluating request", p::flow_id(flow.id()), p::socket_id(connection.native_handle()), p::status_code(static_cast<std::uint32_t>(error.status())));
            handle_http_error(flow, error, success.capex().trace(), connection, std::forward<Args>(args)...);
        } catch(const std::system_error& error) {
            const bool canceled = error.code() == std::errc::operation_canceled;
            const auto level = canceled ? udho::logging::severity::debug : udho::logging::severity::error;
            UDHO_LOG(level, "www::terminal", canceled ? "Request processing canceled" : "System error while evaluating request", p::flow_id(flow.id()), p::socket_id(connection.native_handle()), p::exception(error.code().message()));
            handle_error(flow, error.code(), success.capex().trace(), connection, std::forward<Args>(args)...);
        } catch(const boost::system::system_error& error) {
            const bool end_of_stream = error.code() == boost::beast::http::error::end_of_stream || error.code() == boost::asio::error::eof;
            const auto level = end_of_stream ? udho::logging::severity::debug : udho::logging::severity::error;
            UDHO_LOG(level, "www::terminal", end_of_stream ? "Peer closed connection" : "Boost.System error while evaluating request", p::flow_id(flow.id()), p::socket_id(connection.native_handle()), p::exception(error.code().message()));
            handle_error(flow, error.code(), success.capex().trace(), connection, std::forward<Args>(args)...);
        } catch(const boost::exception& bex) {
            UDHO_LOG_ERROR("www::terminal", "Boost exception while evaluating request", p::flow_id(flow.id()), p::socket_id(connection.native_handle()));
            handle_error(flow, bex, success.capex().trace(), connection, std::forward<Args>(args)...);
        } catch(const udho::view::data::bridges::rendering_error& error) {
            UDHO_LOG_ERROR("www::terminal", "View rendering failed while evaluating request", p::flow_id(flow.id()), p::socket_id(connection.native_handle()), p::exception(error.what()));
            handle_error(flow, error, success.capex().trace(), connection, std::forward<Args>(args)...);
        } catch(const std::exception& ex) {
            UDHO_LOG_ERROR("www::terminal", "Exception while evaluating request", p::flow_id(flow.id()), p::socket_id(connection.native_handle()), p::exception(ex.what()));
            handle_error(flow, ex, success.capex().trace(), connection, std::forward<Args>(args)...);
        } catch(...) {
            UDHO_LOG_ERROR("www::terminal", "Unknown exception while evaluating request", p::flow_id(flow.id()), p::socket_id(connection.native_handle()));
            std::runtime_error unknown_error{"Unknown error"};
            handle_error(flow, unknown_error, success.capex().trace(), connection, std::forward<Args>(args)...);
        }
    }

    /**
     * @brief Handles an exception captured from user route/action code.
     *
     * The function retrieves the active response connection from the handler and renders
     * a server-error page using the captured exception and resolved stack trace.
     *
     * @tparam Args Additional runtime argument types.
     * @param capex Captured exception from user code.
     * @param flow Flow that encountered the exception.
     * @param connection Active connection.
     * @param args Additional runtime arguments.
     */
    template <typename... Args>
    void user_error(const udho::exceptions::captured& capex, flow_type& flow, connection_type& connection, Args&&... args){
        namespace p = udho::logging::params;

        handler_type& handler = _composition.template get<handler_type>().component();
        ostream_type& ostream = handler.ostream(flow.id()); // Expect ostream to exist

        assert(ostream.has_exception());

        try{
            capex.rethrow();
        } catch(const udho::http::error& error) {
            const auto level = error.status_class() == boost::beast::http::status_class::server_error ? udho::logging::severity::error : udho::logging::severity::warning;
            UDHO_LOG(level, "www::terminal", "User handler produced an HTTP error", p::flow_id(flow.id()), p::socket_id(connection.native_handle()), p::status_code(static_cast<std::uint32_t>(error.status())));
            if(!error.keep_alive()) {
                auto lambda = [&flow](boost::system::error_code error, std::size_t, bool) -> bool {
                    flow.abort();
                    return false;
                };
                handler.responder(flow.id()).reset_callbacks(std::move(lambda));
            }

            server_error<ostream_type> server_error(ostream);
            cpptrace::stacktrace stacktrace = capex.trace().resolve();
            server_error(error, stacktrace, error.keep_alive());
        } catch(const udho::view::data::bridges::rendering_error& exception) {
            UDHO_LOG_ERROR("www::terminal", "User handler failed while rendering a view", p::flow_id(flow.id()), p::socket_id(connection.native_handle()), p::exception(exception.what()));
            server_error<ostream_type> server_error(ostream);
            cpptrace::stacktrace stacktrace = capex.trace().resolve();
            server_error(exception, stacktrace, true);
        } catch(const std::exception& exception) {
            UDHO_LOG_ERROR("www::terminal", "User handler threw an exception", p::flow_id(flow.id()), p::socket_id(connection.native_handle()), p::exception(exception.what()));
            server_error<ostream_type> server_error(ostream);
            cpptrace::stacktrace stacktrace = capex.trace().resolve();
            server_error(exception, stacktrace, true);
        } catch(const boost::exception& exception) {
            UDHO_LOG_ERROR("www::terminal", "User handler threw a Boost exception", p::flow_id(flow.id()), p::socket_id(connection.native_handle()));
            server_error<ostream_type> server_error(ostream);
            cpptrace::stacktrace stacktrace = capex.trace().resolve();
            server_error(exception, stacktrace, true);
        } catch(...) {
            UDHO_LOG_ERROR("www::terminal", "User handler threw an unknown exception", p::flow_id(flow.id()), p::socket_id(connection.native_handle()));
            std::runtime_error unknown_error{"Unknown error"};
            handle_error(flow, unknown_error, capex.trace(), connection, std::forward<Args>(args)...);
        }
    }

private:

    template <typename... Args>
    void handle_http_error(flow_type& flow, const udho::http::error& error, const trace_type& trace, connection_type& connection, Args&&... args) {
        ostream_type& ostream = get_ostream(flow, error.keep_alive(), connection, std::forward<Args>(args)...);

        if(error.status_class() == boost::beast::http::status_class::client_error) {
            portal_type portal(_composition, _configs, _journal);
            context_type context(ostream, portal, flow.id());

            client_error<context_type> error_page(context);
            error_page(error);
        } else if(error.status_class() == boost::beast::http::status_class::server_error) {
            server_error<ostream_type> server_error(ostream);
            cpptrace::stacktrace stacktrace = trace.resolve();
            server_error(error, stacktrace, error.keep_alive());
         } else {
            ostream.status(error.status());
            ostream << error.what();
            ostream.finish();
        }
    }

    template <typename... Args>
    void handle_error(flow_type& flow, const boost::system::error_code& error, const trace_type& trace, connection_type& connection, Args&&... args) {
        if(error == boost::beast::http::error::end_of_stream || error == boost::asio::error::eof) {
            flow.abort();
        } else {
            ostream_type& ostream = get_ostream(flow, false, connection, std::forward<Args>(args)...);

            server_error<ostream_type> server_error(ostream);
            cpptrace::stacktrace stacktrace = trace.resolve();
            server_error(error, stacktrace, false);
        }
    }

    template <typename... Args>
    void handle_error(flow_type& flow, const std::error_code& error, const trace_type& trace, connection_type& connection, Args&&... args) {
        if(error.value() == boost::system::errc::operation_canceled) {
            // most likely before of timeout while waiting for HTTP headers
            flow.abort();
        } else {
            ostream_type& ostream = get_ostream(flow, false, connection, std::forward<Args>(args)...);

            server_error<ostream_type> server_error(ostream);
            cpptrace::stacktrace stacktrace = trace.resolve();
            server_error(error, stacktrace, false);
        }
    }

    template <typename... Args>
    void handle_error(flow_type& flow, const boost::exception& exception, const trace_type& trace, connection_type& connection, Args&&... args) {
        ostream_type& ostream = get_ostream(flow, false, connection, std::forward<Args>(args)...);

        server_error<ostream_type> server_error(ostream);
        cpptrace::stacktrace stacktrace = trace.resolve();
        server_error(exception, stacktrace, false);
    }

    template <typename... Args>
    void handle_error(flow_type& flow, const udho::view::data::bridges::rendering_error& exception, const trace_type& trace, connection_type& connection, Args&&... args) {
        ostream_type& ostream = get_ostream(flow, false, connection, std::forward<Args>(args)...);

        server_error<ostream_type> server_error(ostream);
        cpptrace::stacktrace stacktrace = trace.resolve();
        server_error(exception, stacktrace, false);
    }

    template <typename... Args>
    void handle_error(flow_type& flow, const std::exception& exception, const trace_type& trace, connection_type& connection, Args&&... args) {
        ostream_type& ostream = get_ostream(flow, false, connection, std::forward<Args>(args)...);

        server_error<ostream_type> server_error(ostream);
        cpptrace::stacktrace stacktrace = trace.resolve();
        server_error(exception, stacktrace, false);
    }

private:

    template <typename... Args>
    ostream_type& get_ostream(flow_type& flow, bool restart, connection_type& connection, Args&&... args) {
        auto args_tuple = std::forward_as_tuple(std::forward<Args>(args)...);
        auto lambda = [&flow, restart, &connection, args_tuple = std::move(args_tuple)](boost::system::error_code error, std::size_t bytes_written, bool migrate) {
            if(error || migrate) {
                namespace p = udho::logging::params;
                UDHO_LOG_INFO("www::terminal", "Aborted", p::flow_id(flow.id()), p::socket_id(udho::utils::misc::native_handle(connection)), p::exception(error.message()));

                flow.abort();
                return;
            }

            if(restart) {
                std::apply(
                    [&](auto&&... args) {
                        flow.restart(connection, std::forward<Args>(args)...);
                    },
                    args_tuple
                );
            } else {
                flow.abort();
            }
        };

        auto ex_lambda = [&flow, restart, &connection, args_tuple = std::move(args_tuple)](ostream_type& ostream){
            ostream.finish();
        };

        // Responders are scoped to flows, not individual HTTP requests. A preceding
        // successful action may therefore have installed its transition callback on
        // this responder. Reusing that callback for an error response would advance
        // the old action pipeline when the error page finishes, potentially reentering
        // a connection whose current error requires it to close. Re-arm the responder
        // with these terminal callbacks so that this response's restart/abort policy
        // is applied when its output completes.
        handler_type& handler = _composition.template get<handler_type>().component();
        if(handler.exists(flow.id())) {
            auto& responder = handler.responder(flow.id());
            responder.reset_callbacks(std::move(lambda), std::move(ex_lambda));
            ostream_type& ostream = responder.ostream();
            ostream.prepare();
            return ostream;
        } else {
            ostream_type& ostream = handler.add(flow.id(), connection, std::move(lambda), std::move(ex_lambda));
            ostream.prepare();
            return ostream;
        }
    }

private:
    composition_type&   _composition;
    configs_type&       _configs;
    const journal_type& _journal;
};

// } terminal


}
}

#endif // UDHO_WWW_TERMINAL_H
