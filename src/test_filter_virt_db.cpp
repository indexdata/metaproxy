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
#include <string.h>

#include <metaproxy/util.hpp>
#include "filter_virt_db.hpp"
#include "filter_backend_test.hpp"
#include "filter_log.hpp"

#include <metaproxy/router_chain.hpp>
#include <metaproxy/package.hpp>

#define BOOST_TEST_MAIN
#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>

#include <yaz/zgdu.h>
#include <yaz/pquery.h>
#include <yaz/otherinfo.h>
#include <yaz/diagbib1.h>
#include <yaz/oid_db.h>
#include <yaz/proto.h>
#include <map>
using namespace boost::unit_test;

namespace mp = metaproxy_1;

BOOST_AUTO_TEST_CASE( test_filter_virt_db_1 )
{
    try
    {
        mp::filter::VirtualDB vdb;
    }
    catch ( ... ) {
        BOOST_CHECK (false);
    }
}

BOOST_AUTO_TEST_CASE( test_filter_virt_db_2 )
{
    try
    {
        mp::RouterChain router;

        mp::filter::VirtualDB vdb;

        router.append(vdb);

        // Create package with Z39.50 init request in it
        // Since there is not vhost given, the virt will make its
        // own init response (regardless of backend)
        mp::Package pack;

        mp::odr odr;
        Z_APDU *apdu = zget_APDU(odr, Z_APDU_initRequest);

        BOOST_CHECK(apdu);

        pack.request() = apdu;

        // Put it in router
        pack.router(router).move();

        // Inspect that we got Z39.50 init Response OK.
        yazpp_1::GDU *gdu = &pack.response();

        BOOST_CHECK(!pack.session().is_closed());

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


static void init(mp::Package &pack, mp::Router &router)
{
    // Create package with Z39.50 init request in it
    mp::odr odr;
    Z_APDU *apdu = zget_APDU(odr, Z_APDU_initRequest);

    BOOST_CHECK(apdu);
    if (!apdu)
        return;

    pack.request() = apdu;

    // Put it in router
    pack.router(router).move();

    // Inspect that we got Z39.50 init response
    yazpp_1::GDU *gdu = &pack.response();

    BOOST_CHECK(!pack.session().is_closed());

    Z_GDU *z_gdu = gdu->get();
    BOOST_CHECK(z_gdu);
    if (!z_gdu)
        return;
    BOOST_CHECK_EQUAL(z_gdu->which, Z_GDU_Z3950);
    BOOST_CHECK_EQUAL(z_gdu->u.z3950->which, Z_APDU_initResponse);
}

static void search(mp::Package &pack, mp::Router &router,
                   const std::string &query, const char *db,
                   const char *setname)
{
    // Create package with Z39.50 search request in it

    mp::odr odr;
    Z_APDU *apdu = zget_APDU(odr, Z_APDU_searchRequest);

    mp::util::pqf(odr, apdu, query);

    apdu->u.searchRequest->resultSetName = odr_strdup(odr, setname);

    apdu->u.searchRequest->num_databaseNames = 1;
    apdu->u.searchRequest->databaseNames = (char**)
        odr_malloc(odr, sizeof(char *));
    apdu->u.searchRequest->databaseNames[0] = odr_strdup(odr, db);

    BOOST_CHECK(apdu);
    if (!apdu)
        return;

    pack.request() = apdu;

    Z_GDU *gdu_test = pack.request().get();
    BOOST_CHECK(gdu_test);

    // Put it in router
    pack.router(router).move();

    // Inspect that we got Z39.50 search response
    yazpp_1::GDU *gdu = &pack.response();

    BOOST_CHECK(!pack.session().is_closed());

    Z_GDU *z_gdu = gdu->get();
    BOOST_CHECK(z_gdu);
    if (!z_gdu)
        return;
    BOOST_CHECK_EQUAL(z_gdu->which, Z_GDU_Z3950);
    BOOST_CHECK_EQUAL(z_gdu->u.z3950->which, Z_APDU_searchResponse);
}

static void present(mp::Package &pack, mp::Router &router,
                    int start, int number,
                    const char *setname)
{
    // Create package with Z39.50 present request in it

    mp::odr odr;
    Z_APDU *apdu = zget_APDU(odr, Z_APDU_presentRequest);

    apdu->u.presentRequest->resultSetId  = odr_strdup(odr, setname);
    *apdu->u.presentRequest->resultSetStartPoint = start;
    *apdu->u.presentRequest->numberOfRecordsRequested = number;

    BOOST_CHECK(apdu);
    if (!apdu)
        return;

    pack.request() = apdu;

    Z_GDU *gdu_test = pack.request().get();
    BOOST_CHECK(gdu_test);

    // Put it in router
    pack.router(router).move();

    // Inspect that we got Z39.50 present response
    yazpp_1::GDU *gdu = &pack.response();

    BOOST_CHECK(!pack.session().is_closed());

    Z_GDU *z_gdu = gdu->get();
    BOOST_CHECK(z_gdu);
    if (!z_gdu)
        return;
    BOOST_CHECK_EQUAL(z_gdu->which, Z_GDU_Z3950);
    BOOST_CHECK_EQUAL(z_gdu->u.z3950->which, Z_APDU_presentResponse);
}

BOOST_AUTO_TEST_CASE( test_filter_virt_db_3 )
{
    try
    {
        mp::RouterChain router;

        mp::filter::Log filter_log1("FRONT");
#if 0
        router.append(filter_log1);
#endif

        mp::filter::VirtualDB vdb;
        router.append(vdb);
        vdb.add_map_db2target("Default", "localhost:210", "");
        mp::filter::Log filter_log2("BACK");
#if 0
        router.append(filter_log2);
#endif
        mp::filter::BackendTest btest;
        router.append(btest);

        mp::Session session1;
        mp::Origin origin1;

        {
            mp::Package pack(session1, origin1);
            init(pack, router);
        }
        {
            // search for database for which there is no map
            mp::Package pack(session1, origin1);
            search(pack, router, "computer", "bad_database", "default");
        }
        {
            // search for database for which there a map
            mp::Package pack(session1, origin1);
            search(pack, router, "other", "Default", "default");
        }
        {
            // present from last search
            mp::Package pack(session1, origin1);
            present(pack, router, 1, 2, "default");
        }
    }
    catch ( ... ) {
        BOOST_CHECK (false);
    }
}


// Backend without named result sets: each session holds one result
// set, the term last searched for, which a present returns as the
// record <t>term</t>. Counts inits and closes.
class FilterOneSetBackend: public mp::filter::Base {
public:
    mutable std::map<mp::Session, std::string> terms;
    mutable int inits;
    mutable int closes;
    FilterOneSetBackend() : inits(0), closes(0) {}
    void process(mp::Package &package) const {
        if (package.session().is_closed())
        {
            closes++;
            terms.erase(package.session());
            return;
        }
        Z_GDU *gdu = package.request().get();
        if (!gdu || gdu->which != Z_GDU_Z3950)
            return;
        mp::odr odr;
        Z_APDU *apdu = gdu->u.z3950;
        if (apdu->which == Z_APDU_initRequest)
        {
            inits++;
            package.response() = odr.create_initResponse(apdu, 0, 0);
        }
        else if (apdu->which == Z_APDU_searchRequest)
        {
            Z_Query *q = apdu->u.searchRequest->query;
            Z_Term *term = q->u.type_1->RPNStructure->u.simple->u.
                attributesPlusTerm->term;
            terms[package.session()] = std::string(
                (const char *) term->u.general->buf, term->u.general->len);
            Z_APDU *res = odr.create_searchResponse(apdu, 0, 0);
            *res->u.searchResponse->resultCount = 1;
            package.response() = res;
        }
        else if (apdu->which == Z_APDU_presentRequest)
        {
            std::string rec = "<t>" + terms[package.session()] + "</t>";
            Z_APDU *res = odr.create_presentResponse(apdu, 0, 0);
            Z_PresentResponse *pr = res->u.presentResponse;
            *pr->numberOfRecordsReturned = 1;
            Z_NamePlusRecordList *nprl = (Z_NamePlusRecordList *)
                odr_malloc(odr, sizeof(*nprl));
            nprl->num_records = 1;
            nprl->records = (Z_NamePlusRecord **)
                odr_malloc(odr, sizeof(*nprl->records));
            nprl->records[0] = (Z_NamePlusRecord *)
                odr_malloc(odr, sizeof(Z_NamePlusRecord));
            nprl->records[0]->databaseName = 0;
            nprl->records[0]->which = Z_NamePlusRecord_databaseRecord;
            nprl->records[0]->u.databaseRecord = z_ext_record_oid(
                odr, yaz_oid_recsyn_xml, rec.c_str(), rec.length());
            pr->records = (Z_Records *) odr_malloc(odr, sizeof(Z_Records));
            pr->records->which = Z_Records_DBOSD;
            pr->records->u.databaseOrSurDiagnostics = nprl;
            package.response() = res;
        }
    }
    void configure(const xmlNode *ptr, bool test_only, const char *path) {}
};

struct OneSetChain {
    mp::RouterChain router;
    mp::filter::VirtualDB vdb;
    FilterOneSetBackend backend;
    mp::Session session;
    OneSetChain() {
        const char *conf =
            "<filter type=\"virt_db\""
            " xmlns=\"http://indexdata.com/metaproxy\">"
            "<max-backends>3</max-backends>"
            "<virtual><database>db*</database><target>t</target></virtual>"
            "<virtual><database>other*</database><target>t</target>"
            "</virtual>"
            "</filter>";
        xmlDocPtr doc = xmlParseMemory(conf, strlen(conf));
        BOOST_REQUIRE(doc);
        vdb.configure(xmlDocGetRootElement(doc), false, 0);
        xmlFreeDoc(doc);
        router.append(vdb);
        router.append(backend);
        mp::odr odr;
        Z_GDU *gdu = send(zget_APDU(odr, Z_APDU_initRequest));
        BOOST_REQUIRE(gdu && gdu->which == Z_GDU_Z3950 &&
                      gdu->u.z3950->which == Z_APDU_initResponse);
    }
    ~OneSetChain() {
        mp::Package pack;
        pack.session() = session;
        pack.session().close();
        pack.router(router).move();
    }
    // Sends apdu; the response lives until the next send.
    Z_GDU *send(Z_APDU *apdu) {
        mp::Package p;
        p.session() = session;
        p.request() = apdu;
        p.router(router).move();
        response = p.response();
        return response.get();
    }
    // Searches term in db into result set name; true if it worked.
    bool search(const char *db, const char *term, const char *name) {
        mp::odr odr;
        Z_APDU *apdu = zget_APDU(odr, Z_APDU_searchRequest);
        mp::util::pqf(odr, apdu, term);
        apdu->u.searchRequest->resultSetName = odr_strdup(odr, name);
        apdu->u.searchRequest->num_databaseNames = 1;
        apdu->u.searchRequest->databaseNames = (char **)
            odr_malloc(odr, sizeof(char *));
        apdu->u.searchRequest->databaseNames[0] = odr_strdup(odr, db);
        Z_GDU *gdu = send(apdu);
        return gdu && gdu->which == Z_GDU_Z3950 &&
            gdu->u.z3950->which == Z_APDU_searchResponse &&
            !gdu->u.z3950->u.searchResponse->records;
    }
    // The record of result set name, or "gone" if the set does not
    // exist.
    std::string present(const char *name) {
        mp::odr odr;
        Z_APDU *apdu = zget_APDU(odr, Z_APDU_presentRequest);
        apdu->u.presentRequest->resultSetId = odr_strdup(odr, name);
        Z_GDU *gdu = send(apdu);
        BOOST_REQUIRE(gdu && gdu->which == Z_GDU_Z3950 &&
                      gdu->u.z3950->which == Z_APDU_presentResponse);
        Z_Records *r = gdu->u.z3950->u.presentResponse->records;
        BOOST_REQUIRE(r);
        if (r->which == Z_Records_NSD)
        {
            BOOST_CHECK_EQUAL(*r->u.nonSurrogateDiagnostic->condition,
                              YAZ_BIB1_SPECIFIED_RESULT_SET_DOES_NOT_EXIST);
            return "gone";
        }
        BOOST_REQUIRE(r->which == Z_Records_DBOSD);
        Odr_oct *oct = r->u.databaseOrSurDiagnostics->records[0]->
            u.databaseRecord->u.octet_aligned;
        return std::string((const char *) oct->buf, oct->len);
    }
    int open() { return backend.inits - backend.closes; }
    yazpp_1::GDU response;
};

// Without named result sets each result set needs a backend session
// of its own; max-backends limits them.
BOOST_AUTO_TEST_CASE( test_filter_virt_db_max_backends )
{
    OneSetChain c;
    BOOST_CHECK(c.search("db", "a", "s1"));
    BOOST_CHECK(c.search("db", "b", "s2"));
    BOOST_CHECK(c.search("db", "c", "s3"));
    BOOST_CHECK_EQUAL(c.backend.inits, 3);
    BOOST_CHECK_EQUAL(c.present("s1"), "<t>a</t>");
    BOOST_CHECK_EQUAL(c.present("s2"), "<t>b</t>");
    BOOST_CHECK_EQUAL(c.present("s3"), "<t>c</t>");

    // s4 reuses the backend of s1, used least recently
    BOOST_CHECK(c.search("db", "d", "s4"));
    BOOST_CHECK_EQUAL(c.backend.inits, 3);
    BOOST_CHECK_EQUAL(c.present("s1"), "gone");
    BOOST_CHECK_EQUAL(c.present("s2"), "<t>b</t>");
    BOOST_CHECK_EQUAL(c.present("s4"), "<t>d</t>");

    int i;
    for (i = 5; i < 50; i++)
    {
        char name[10];
        sprintf(name, "s%d", i);
        BOOST_CHECK(c.search("db", "x", name));
    }
    BOOST_CHECK_EQUAL(c.backend.inits, 3);
    BOOST_CHECK_EQUAL(c.open(), 3);

    // other databases: the least recently used backend is closed
    for (i = 0; i < 6; i++)
    {
        char db[10];
        sprintf(db, "other%d", i);
        BOOST_CHECK(c.search(db, "y", "o"));
    }
    BOOST_CHECK_EQUAL(c.open(), 3);
    BOOST_CHECK_EQUAL(c.backend.closes, 6);
}

// Replacing a result set must not change another.
BOOST_AUTO_TEST_CASE( test_filter_virt_db_replace_set )
{
    OneSetChain c;
    BOOST_CHECK(c.search("db", "a", "s1"));
    BOOST_CHECK(c.search("db", "b", "s2"));
    BOOST_CHECK(c.search("db", "c", "s2"));
    BOOST_CHECK_EQUAL(c.present("s1"), "<t>a</t>");
    BOOST_CHECK_EQUAL(c.present("s2"), "<t>c</t>");
    BOOST_CHECK_EQUAL(c.backend.inits, 2);

    // also when the set is replaced with one on other databases
    OneSetChain d;
    BOOST_CHECK(d.search("dbA", "a", "s1"));
    BOOST_CHECK(d.search("dbB", "b", "s2"));
    BOOST_CHECK(d.search("dbA", "c", "s2"));
    BOOST_CHECK_EQUAL(d.present("s1"), "<t>a</t>");
    BOOST_CHECK_EQUAL(d.present("s2"), "<t>c</t>");
    BOOST_CHECK_EQUAL(d.backend.inits, 3);
}

// A present uses the backend of its set too: the set least recently
// searched or presented goes first.
BOOST_AUTO_TEST_CASE( test_filter_virt_db_present_use )
{
    OneSetChain c;
    BOOST_CHECK(c.search("db", "a", "s1"));
    BOOST_CHECK(c.search("db", "b", "s2"));
    BOOST_CHECK(c.search("db", "c", "s3"));
    BOOST_CHECK_EQUAL(c.present("s1"), "<t>a</t>");
    BOOST_CHECK(c.search("db", "d", "s4"));
    BOOST_CHECK_EQUAL(c.present("s1"), "<t>a</t>");
    BOOST_CHECK_EQUAL(c.present("s2"), "gone");
    BOOST_CHECK_EQUAL(c.present("s3"), "<t>c</t>");
    BOOST_CHECK_EQUAL(c.present("s4"), "<t>d</t>");
}

// A search that cannot be served closes no backend.
BOOST_AUTO_TEST_CASE( test_filter_virt_db_bad_database_at_limit )
{
    OneSetChain c;
    BOOST_CHECK(c.search("db", "a", "s1"));
    BOOST_CHECK(c.search("other", "b", "s2"));
    BOOST_CHECK(c.search("db1", "c", "s3"));
    BOOST_CHECK(!c.search("nosuch", "d", "s4"));
    BOOST_CHECK_EQUAL(c.backend.closes, 0);
    BOOST_CHECK_EQUAL(c.present("s1"), "<t>a</t>");
    BOOST_CHECK_EQUAL(c.present("s2"), "<t>b</t>");
    BOOST_CHECK_EQUAL(c.present("s3"), "<t>c</t>");
}

/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */

