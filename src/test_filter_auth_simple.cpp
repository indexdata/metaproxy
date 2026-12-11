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
#include <iostream>
#include <stdexcept>
#include <stdio.h>
#include <string.h>
#include <list>
#include <string>
#include <yaz/diagbib1.h>
#include <yaz/pquery.h>

#include "filter_auth_simple.hpp"
#include <metaproxy/util.hpp>
#include <metaproxy/router_chain.hpp>
#include <metaproxy/package.hpp>

#define BOOST_TEST_MAIN
#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>

using namespace boost::unit_test;
namespace mp = metaproxy_1;

class FilterBounceInit: public mp::filter::Base {
public:
    void process(mp::Package & package) const {

        if (package.session().is_closed())
        {
            // std::cout << "Got Close.\n";
        }

        Z_GDU *gdu = package.request().get();
        if (gdu && gdu->which == Z_GDU_Z3950)
        {
            // std::cout << "Got PDU. Sending init response\n";
            mp::odr odr;
            Z_APDU *apdu = odr.create_initResponse(gdu->u.z3950, 0, 0);
            package.response() = apdu;
        }
        package.move();
    };
    void configure(const xmlNode* ptr, bool test_only, const char *path) {};
};


BOOST_AUTO_TEST_CASE( test_filter_auth_simple_1 )
{
    try
    {
        mp::filter::AuthSimple lf;
    }
    catch ( ... ) {
        BOOST_CHECK (false);
    }
}

BOOST_AUTO_TEST_CASE( test_filter_auth_simple2 )
{
    try
    {
        mp::RouterChain router;

        mp::filter::AuthSimple auth;
        FilterBounceInit bounce;

        router.append(auth);
        router.append(bounce);

        // Create package with Z39.50 init request in it
        mp::Package pack;

        mp::odr odr;
        Z_APDU *apdu = zget_APDU(odr, Z_APDU_initRequest);

        pack.request() = apdu;
        // Done creating query.

        // Put it in router
        pack.router(router).move();

        // Inspect that we got Z39.50 init response
        yazpp_1::GDU *gdu = &pack.response();

        Z_GDU *z_gdu = gdu->get();
        BOOST_CHECK(z_gdu);
        if (z_gdu) {
            BOOST_CHECK_EQUAL(z_gdu->which, Z_GDU_Z3950);
            BOOST_CHECK_EQUAL(z_gdu->u.z3950->which, Z_APDU_initResponse);
        }
    }
    catch ( ... ) {
        BOOST_CHECK (false);
    }
}

// Backend: answers init, search and present, and counts the searches
// that reach it.
class FilterBackend: public mp::filter::Base {
public:
    mutable int searches;
    FilterBackend() : searches(0) {}
    void process(mp::Package &package) const {
        Z_GDU *gdu = package.request().get();
        if (!gdu || gdu->which != Z_GDU_Z3950)
            return;
        mp::odr odr;
        Z_APDU *apdu = gdu->u.z3950;
        if (apdu->which == Z_APDU_initRequest)
            package.response() = odr.create_initResponse(apdu, 0, 0);
        else if (apdu->which == Z_APDU_searchRequest)
        {
            searches++;
            package.response() = odr.create_searchResponse(apdu, 0, 0);
        }
        else if (apdu->which == Z_APDU_presentRequest)
            package.response() = odr.create_presentResponse(apdu, 0, 0);
    }
    void configure(const xmlNode *ptr, bool test_only, const char *path) {}
};

static void write_file(const char *fname, const char *content)
{
    FILE *f = fopen(fname, "w");
    BOOST_REQUIRE(f);
    fputs(content, f);
    fclose(f);
}

// auth_simple with user u (password pw, database db1) and, with
// targets, user u allowed target t1 only. The registers are read by
// configure, so the files go right after.
struct AuthChain {
    mp::RouterChain router;
    mp::filter::AuthSimple auth;
    FilterBackend backend;
    mp::Session session;
    AuthChain(bool targets) {
        const char *users = "test_filter_auth_simple.users";
        const char *tgts = "test_filter_auth_simple.targets";
        write_file(users, "u:pw:db1\n");
        std::string conf = std::string("<filter type=\"auth_simple\">"
                                       "<userRegister>") + users +
            "</userRegister>";
        if (targets)
        {
            write_file(tgts, "u:t1\n");
            conf += std::string("<targetRegister>") + tgts +
                "</targetRegister>";
        }
        conf += "</filter>";
        xmlDocPtr doc = xmlParseMemory(conf.c_str(), conf.length());
        BOOST_REQUIRE(doc);
        auth.configure(xmlDocGetRootElement(doc), false, 0);
        xmlFreeDoc(doc);
        remove(users);
        remove(tgts);
        router.append(auth);
        router.append(backend);
    }
    ~AuthChain() {
        mp::Package pack;
        pack.session() = session;
        pack.session().close();
        pack.router(router).move();
    }
    // Sends apdu; returns the type of the response APDU.
    int send(Z_APDU *apdu) {
        mp::Package pack;
        pack.session() = session;
        pack.request() = apdu;
        pack.router(router).move();
        Z_GDU *gdu = pack.response().get();
        BOOST_REQUIRE(gdu && gdu->which == Z_GDU_Z3950);
        last_close_reason = -1;
        if (gdu->u.z3950->which == Z_APDU_close)
            last_close_reason = *gdu->u.z3950->u.close->closeReason;
        last_ok = true;
        if (gdu->u.z3950->which == Z_APDU_initResponse)
            last_ok = *gdu->u.z3950->u.initResponse->result;
        if (gdu->u.z3950->which == Z_APDU_searchResponse)
            last_ok = !gdu->u.z3950->u.searchResponse->records;
        return gdu->u.z3950->which;
    }
    int init(const char *user, const char *password, const char *target) {
        mp::odr odr;
        Z_APDU *apdu = zget_APDU(odr, Z_APDU_initRequest);
        Z_IdAuthentication *auth = (Z_IdAuthentication *)
            odr_malloc(odr, sizeof(*auth));
        auth->which = Z_IdAuthentication_idPass;
        auth->u.idPass = (Z_IdPass *) odr_malloc(odr, sizeof(Z_IdPass));
        auth->u.idPass->groupId = 0;
        auth->u.idPass->userId = odr_strdup(odr, user);
        auth->u.idPass->password = odr_strdup(odr, password);
        apdu->u.initRequest->idAuthentication = auth;
        if (target)
        {
            std::list<std::string> t;
            t.push_back(target);
            mp::util::set_vhost_otherinfo(
                &apdu->u.initRequest->otherInfo, odr, t);
        }
        return send(apdu);
    }
    int search(const char *db) {
        mp::odr odr;
        Z_APDU *apdu = zget_APDU(odr, Z_APDU_searchRequest);
        mp::util::pqf(odr, apdu, "x");
        apdu->u.searchRequest->num_databaseNames = 1;
        apdu->u.searchRequest->databaseNames = (char **)
            odr_malloc(odr, sizeof(char *));
        apdu->u.searchRequest->databaseNames[0] = odr_strdup(odr, db);
        return send(apdu);
    }
    int last_close_reason;
    bool last_ok;
};

// With a user register, a session must authenticate before it may
// search, scan or do anything else.
BOOST_AUTO_TEST_CASE( test_filter_auth_simple_no_init )
{
    AuthChain c(false);
    BOOST_CHECK_EQUAL(c.search("db1"), Z_APDU_close);
    BOOST_CHECK_EQUAL(c.last_close_reason, Z_Close_securityViolation);
    BOOST_CHECK_EQUAL(c.backend.searches, 0);

    AuthChain d(false);
    mp::odr odr;
    BOOST_CHECK_EQUAL(d.send(zget_APDU(odr, Z_APDU_presentRequest)),
                      Z_APDU_close);
    BOOST_CHECK_EQUAL(d.last_close_reason, Z_Close_securityViolation);

    AuthChain e(false);
    Z_APDU *apdu = zget_APDU(odr, Z_APDU_scanRequest);
    Z_ScanRequest *req = apdu->u.scanRequest;
    YAZ_PQF_Parser pqf = yaz_pqf_create();
    req->termListAndStartPoint =
        yaz_pqf_scan(pqf, odr, &req->attributeSet, "x");
    yaz_pqf_destroy(pqf);
    BOOST_REQUIRE(req->termListAndStartPoint);
    req->num_databaseNames = 1;
    req->databaseNames = (char **) odr_malloc(odr, sizeof(char *));
    req->databaseNames[0] = odr_strdup(odr, "db1");
    BOOST_CHECK_EQUAL(e.send(apdu), Z_APDU_close);
    BOOST_CHECK_EQUAL(e.last_close_reason, Z_Close_securityViolation);
}

BOOST_AUTO_TEST_CASE( test_filter_auth_simple_user )
{
    AuthChain c(false);
    BOOST_CHECK_EQUAL(c.init("u", "bad", 0), Z_APDU_initResponse);
    BOOST_CHECK(!c.last_ok);

    AuthChain d(false);
    BOOST_CHECK_EQUAL(d.init("u", "pw", 0), Z_APDU_initResponse);
    BOOST_CHECK(d.last_ok);
    BOOST_CHECK_EQUAL(d.search("db1"), Z_APDU_searchResponse);
    BOOST_CHECK(d.last_ok);
    BOOST_CHECK_EQUAL(d.backend.searches, 1);
    BOOST_CHECK_EQUAL(d.search("db2"), Z_APDU_searchResponse);
    BOOST_CHECK(!d.last_ok);
    BOOST_CHECK_EQUAL(d.backend.searches, 1);
}

// With both registers, the targets of an authenticated user must be
// checked too.
BOOST_AUTO_TEST_CASE( test_filter_auth_simple_user_and_targets )
{
    AuthChain c(true);
    BOOST_CHECK_EQUAL(c.init("u", "pw", "t2"), Z_APDU_initResponse);
    BOOST_CHECK(!c.last_ok);

    AuthChain d(true);
    BOOST_CHECK_EQUAL(d.init("u", "pw", "t1"), Z_APDU_initResponse);
    BOOST_CHECK(d.last_ok);
}

// The client can disconnect while its init is still on its way to
// auth_simple. The init must not register the user of the closed
// session, or the entry stays for good.
BOOST_AUTO_TEST_CASE( test_filter_auth_simple_init_after_close )
{
    AuthChain c(false);
    {
        mp::Package pack;
        pack.session() = c.session;
        pack.session().close();
        pack.router(c.router).move();
    }
    // c.session is a copy that is still open, as with the init
    BOOST_CHECK_EQUAL(c.init("u", "pw", 0), Z_APDU_initResponse);

    // a package for the session shows whether auth_simple has its user
    BOOST_CHECK_EQUAL(c.search("db1"), Z_APDU_close);
    BOOST_CHECK_EQUAL(c.last_close_reason, Z_Close_securityViolation);
    BOOST_CHECK_EQUAL(c.backend.searches, 0);
}

/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */

