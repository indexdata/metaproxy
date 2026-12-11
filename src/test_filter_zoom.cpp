/* This file is part of Metaproxy.
   Copyright (C) Index Data

Metaproxy is free software; you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free
Software Foundation; either version 2, or (at your option) any later
version.

Metaproxy is distributed in the hope that it will be useful, but WITHOUT ANY
WARRANTY; without even the implied warranty of MERCHANTABILITY or
FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
*/

#include "config.hpp"
#include <string.h>

#include "filter_zoom.hpp"
#include <metaproxy/util.hpp>
#include <metaproxy/router_chain.hpp>
#include <metaproxy/package.hpp>

#include <yaz/oid_db.h>
#include <yaz/otherinfo.h>
#include <libxml/parser.h>

#define BOOST_TEST_MAIN
#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>

using namespace boost::unit_test;
namespace mp = metaproxy_1;

// zoom with IP authentication: 10.9.8.7 is allowed without a lookup;
// for any other IP, the lookup at auth_url, where nothing listens,
// fails, and so does the init. 192.0.2.1 is a trusted proxy.
static const char *conf =
    "<filter type=\"zoom\">"
    "<torus auth_url=\"http://127.0.0.1:1/\" allow_ip=\"10.9.8.7\""
    " trust_client_ip=\"192.0.2.1\"/>"
    "</filter>";

// Sends an init from peer, with client_ip as client IP information if
// given; returns whether the init succeeded.
static bool init(const char *peer, const char *client_ip)
{
    mp::RouterChain router;
    mp::filter::Zoom zoom;
    xmlDocPtr doc = xmlParseMemory(conf, (int) strlen(conf));
    BOOST_REQUIRE(doc);
    zoom.configure(xmlDocGetRootElement(doc), false, 0);
    xmlFreeDoc(doc);
    router.append(zoom);

    mp::odr odr;
    Z_APDU *apdu = zget_APDU(odr, Z_APDU_initRequest);
    if (client_ip)
        yaz_oi_set_string_oid(&apdu->u.initRequest->otherInfo, odr,
                              yaz_oid_userinfo_client_ip, 1, client_ip);
    mp::Session session;
    mp::Package pack(session, mp::Origin());
    pack.origin().set_tcpip_address(std::string(peer) + " 210",
                                    session.id());
    pack.request() = apdu;
    pack.router(router).move();
    Z_GDU *gdu = pack.response().get();
    BOOST_REQUIRE(gdu && gdu->which == Z_GDU_Z3950 &&
                  gdu->u.z3950->which == Z_APDU_initResponse);
    bool ok = *gdu->u.z3950->u.initResponse->result;

    mp::Package close_pack(session, mp::Origin());
    close_pack.session().close();
    close_pack.router(router).move();
    return ok;
}

BOOST_AUTO_TEST_CASE( test_filter_zoom_allowed_peer )
{
    BOOST_CHECK(init("10.9.8.7", 0));
    BOOST_CHECK(!init("198.51.100.5", 0));
}

// A client must not get in by claiming an allowed IP.
BOOST_AUTO_TEST_CASE( test_filter_zoom_client_ip_untrusted )
{
    BOOST_CHECK(!init("198.51.100.5", "10.9.8.7"));
}

// A trusted proxy tells the IP of its client: the last address, which
// it added itself, not one its client claimed before it.
BOOST_AUTO_TEST_CASE( test_filter_zoom_client_ip_trusted )
{
    BOOST_CHECK(init("192.0.2.1", "10.9.8.7"));
    BOOST_CHECK(init("192.0.2.1", "198.51.100.5, 10.9.8.7"));
    BOOST_CHECK(!init("192.0.2.1", "10.9.8.7, 198.51.100.5"));
}

/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */
