/*
     This file is part of libhttpserver
     Copyright (C) 2011-2019 Sebastiano Merlino

     This library is free software; you can redistribute it and/or
     modify it under the terms of the GNU Lesser General Public
     License as published by the Free Software Foundation; either
     version 2.1 of the License, or (at your option) any later version.

     This library is distributed in the hope that it will be useful,
     but WITHOUT ANY WARRANTY; without even the implied warranty of
     MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
     Lesser General Public License for more details.

     You should have received a copy of the GNU Lesser General Public
     License along with this library; if not, write to the Free Software
     Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301
     USA
*/

// The PIMPL split removed the transitive include of http_endpoint.hpp
// from webserver.hpp, so the include guard below is
// HTTPSERVER_COMPILATION-only: this header is internal and never
// reachable from the public umbrella headers.
#if !defined(HTTPSERVER_COMPILATION)
#error "httpserver/detail/http_endpoint.hpp is internal; only include it when compiling libhttpserver (HTTPSERVER_COMPILATION must be defined)."
#endif

#ifndef SRC_HTTPSERVER_DETAIL_HTTP_ENDPOINT_HPP_
#define SRC_HTTPSERVER_DETAIL_HTTP_ENDPOINT_HPP_

// cpplint errors on regex because it is replaced (in Chromium) by re2 google library.
// We don't have that alternative here (and we are actively avoiding dependencies).
#include <regex>  // NOLINT [build/c++11]
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace httpserver {

namespace detail {

// Flags for every regex that is matched against a request path.
//
// The path is client input and can be tens of thousands of characters long.
// libstdc++'s default matcher recurses once per character, so a path like
// that overflows the thread stack even with a simple pattern such as
// [0-9]+ — one ~30 KB path on a patterned route killed the worker with a
// SIGSEGV before routing or auth ran (GHSA-c8wv-gqw9-gxqf). __polynomial
// selects libstdc++'s other matcher, which works in a loop. The only thing
// that matcher cannot do is back-references, and the extended grammar has
// none. With other C++ libraries nothing changes: their matchers do not
// recurse per character on the call stack.
#ifdef __GLIBCXX__
inline constexpr auto route_regex_flags = std::regex::extended | std::regex::icase | std::regex::nosubs | std::regex_constants::__polynomial;
#else
inline constexpr auto route_regex_flags = std::regex::extended | std::regex::icase | std::regex::nosubs;
#endif

/**
 * Class representing an Http Endpoint. It is an abstraction used by the APIs.
**/
class http_endpoint {
 public:
     /**
      * Copy constructor. It is useful expecially to copy regex_t structure that contains dinamically allocated data.
      * @param h The http_endpoint to copy
     **/
     http_endpoint(const http_endpoint& h);

     /**
      * Class Destructor
     **/
     ~http_endpoint();  // if inlined it causes problems during ruby wrapper compiling

     /**
      * Operator overload for "less than operator". It is used to order endpoints in maps.
      * @param b The http_endpoint to compare to
      * @return boolean indicating if this is less than b.
     **/
     bool operator <(const http_endpoint& b) const;

     /**
      * Operator overload for "assignment operator". It is used to copy endpoints to existing objects.
      * Is is functional expecially to copy regex_t structure that contains dinamically allocated data.
      * @param h The http_endpoint to copy
      * @return a reference to the http_endpoint obtained
     **/
     http_endpoint& operator =(const http_endpoint& h);

     /**
      * Method indicating if this endpoint 'matches' with the one passed. A passed endpoint matches a registered endpoint if
      * the regex represented by the registered endpoint matches the passed one.
      * @param url The endpoint to match
      * @return true if the passed endpoint matches this.
     **/
     bool match(const http_endpoint& url) const;

     /**
      * Method used to get the complete endpoint url
      * @return a string representing the url
     **/
     const std::string& get_url_complete() const {
         return url_complete;
     }

     const std::string& get_url_normalized() const {
         return url_normalized;
     }

     /**
      * Method used to get all pars defined inside an url.
      * @return a vector of strings representing all found pars.
     **/
     const std::vector<std::string>& get_url_pars() const {
         return url_pars;
     }

     /**
      * Method used to get all pieces of an url; considering an url splitted by '/'.
      * @return a vector of strings representing all found pieces.
     **/
     const std::vector<std::string>& get_url_pieces() const {
         return url_pieces;
     }

     /**
      * Method used to get indexes of all parameters inside url
      * @return a vector of int indicating all positions.
     **/
     const std::vector<int>& get_chunk_positions() const {
         return chunk_positions;
     }

     bool is_family_url() const {
         return family_url;
     }

     bool is_regex_compiled() const {
         return reg_compiled;
     }

     /**
      * Default constructor of the class.
     **/
     http_endpoint():
         url_complete("/"),
         url_normalized("/"),
         re_url_normalized(std::regex("")),  // initialize empty
         family_url(false),
         reg_compiled(false) { }

     /**
      * Constructor of the class http_endpoint. It is used to initialize an http_endpoint starting from a string form URL.
      * @param url The string representation of the endpoint. All endpoints are in the form "/path/to/resource".
      * @param family boolean that indicates if the endpoint is a family endpoint.
      *                A family endpoint is an endpoint that identifies a root and all its child like the same resource.
      *                For example, if I identify "/path/" like a family endpoint and I associate to it the resource "A", also
      *                "/path/to/res/" is automatically associated to resource "A". Default is false.
      * @param registration boolean that indicates to the system if this is an endpoint that need to be registered to a webserver
      *                     or it is simply an endpoint to be used for comparisons. Default is false.
      * @param use_regex boolean that indicates if regexes are checked or not. Default is false.
     **/
     http_endpoint(const std::string& url,
             bool family = false,
             bool registration = false,
             bool use_regex = false);

 private:
     /**
      * The canonicalized pattern text. The constructor sets it to the
      * url argument (lower-cased when CASE_INSENSITIVE is defined),
      * then strips a single trailing '/' and prepends a leading '/'
      * if absent — so it always begins with '/' and a bare "/" stays
      * "/". Parameter segments are kept verbatim ("{name}" or
      * "{name|regex}"). This is the canonical per-route key text.
     **/
     std::string url_complete;

     /**
      * The regex source string built from the pattern. The constructor
      * seeds it with "^/" when use_regex is set ("/" otherwise), then
      * appends per '/'-segment: literal segments verbatim, joined by
      * '/' (a FIRST segment starting with '^' replaces the seed so the
      * anchor is kept verbatim); parameter segments contribute the
      * user regex from "{name|regex}", or "([^\/]+)" for a bare
      * "{name}". When use_regex is set, compile_regex_url() appends a
      * trailing '$' and compiles this text into re_url_normalized.
      * For non-registration endpoints every part is appended verbatim.
     **/
     std::string url_normalized;

     /**
      * Vector containing parameters extracted from url
     **/
     std::vector<std::string> url_pars;

     /**
      * Pieces the url can be splitted into (consider '/' as separator)
     **/
     std::vector<std::string> url_pieces;

     /**
      * Position of url pieces representing parameters
     **/
     std::vector<int> chunk_positions;

     /**
      * Regex used in comparisons
     **/
     std::regex re_url_normalized;

     /**
      * Boolean indicating wheter the endpoint represents a family
     **/
     bool family_url;

     /**
      * Boolean indicating if the regex is compiled
     **/
     bool reg_compiled;

     // Sub-helpers carved out of the string-ctor to keep each function
     // under the cyclomatic-complexity bar. process_url_part dispatches
     // per-iteration between the three modes (non-registration / literal
     // / parameter), each of which appends its own piece to url_normalized,
     // url_pieces, and (for parameters) url_pars + chunk_positions.
     void normalize_url_complete();
     void process_url_part(const std::vector<std::string>& parts,
                           unsigned int i, bool& first, bool registration);
     void append_non_registration_part(const std::string& part, bool& first);
     void append_literal_url_part(const std::string& part, bool& first);
     void append_parameter_url_part(const std::string& part,
                                    unsigned int i, bool& first);
     void compile_regex_url();
};

}  // namespace detail

}  // namespace httpserver
#endif  // SRC_HTTPSERVER_DETAIL_HTTP_ENDPOINT_HPP_
