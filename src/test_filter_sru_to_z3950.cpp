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
#include "filter_sru_to_z3950.hpp"
#include <metaproxy/util.hpp>
#include "sru_util.hpp"
#include <metaproxy/router_chain.hpp>
#include <metaproxy/package.hpp>

#include <iostream>
#include <stdexcept>
#include <stdio.h>
#include <string.h>

#include <yaz/oid_db.h>
#include <libxml/parser.h>

#define BOOST_TEST_MAIN
#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>

using namespace boost::unit_test;

namespace mp = metaproxy_1;
using namespace mp::util;



// Backend for sru_z3950: init and search succeed with 100 hits; a
// present is answered as the mode says.
class PresentBackend : public mp::filter::Base {
public:
    enum Mode { Exact, More, None, NotOctet, Partial };
    PresentBackend(Mode mode) : m_mode(mode) {}
    void process(mp::Package &package) const
    {
        Z_GDU *gdu = package.request().get();
        if (!gdu || gdu->which != Z_GDU_Z3950)
            return;
        mp::odr odr;
        Z_APDU *apdu = gdu->u.z3950;
        if (apdu->which == Z_APDU_initRequest)
            package.response() = odr.create_initResponse(apdu, 0, 0);
        else if (apdu->which == Z_APDU_searchRequest)
        {
            Z_APDU *res = odr.create_searchResponse(apdu, 0, 0);
            *res->u.searchResponse->resultCount = 100;
            package.response() = res;
        }
        else if (apdu->which == Z_APDU_presentRequest)
        {
            int n = (int) *apdu->u.presentRequest->numberOfRecordsRequested;
            int start = (int) *apdu->u.presentRequest->resultSetStartPoint;
            if (m_mode == More)
                n += 50;
            else if (m_mode == None)
                n = 0;
            else if (m_mode == Partial && n > 2)
                n = 2;  // part of each batch: sru_z3950 asks again
            Z_APDU *res = odr.create_presentResponse(apdu, 0, 0);
            Z_PresentResponse *pr = res->u.presentResponse;
            Z_Records *recs = (Z_Records *) odr_malloc(odr, sizeof(*recs));
            recs->which = Z_Records_DBOSD;
            recs->u.databaseOrSurDiagnostics = (Z_NamePlusRecordList *)
                odr_malloc(odr, sizeof(Z_NamePlusRecordList));
            recs->u.databaseOrSurDiagnostics->num_records = n;
            recs->u.databaseOrSurDiagnostics->records = (Z_NamePlusRecord **)
                odr_malloc(odr, sizeof(Z_NamePlusRecord *) * (n + 1));
            for (int i = 0; i < n; i++)
            {
                // The record names its position
                char xml[40];
                sprintf(xml, "<r>p%d</r>", start + i);
                Z_NamePlusRecord *npr = (Z_NamePlusRecord *)
                    odr_malloc(odr, sizeof(*npr));
                Z_External *ext = (Z_External *) odr_malloc(odr, sizeof(*ext));
                memset(ext, 0, sizeof(*ext));
                ext->direct_reference = odr_oiddup(odr, yaz_oid_recsyn_xml);
                if (m_mode == NotOctet)
                {
                    // An OCTET STRING "<r/>" as single-ASN1-type
                    ext->which = Z_External_single;
                    ext->u.single_ASN1_type =
                        odr_create_Odr_oct(odr, "\x04\x04<r/>", 6);
                }
                else
                {
                    ext->which = Z_External_octet;
                    ext->u.octet_aligned =
                        odr_create_Odr_oct(odr, xml, strlen(xml));
                }
                npr->databaseName = 0;
                npr->which = Z_NamePlusRecord_databaseRecord;
                npr->u.databaseRecord = ext;
                recs->u.databaseOrSurDiagnostics->records[i] = npr;
            }
            pr->records = recs;
            *pr->numberOfRecordsReturned = n;
            package.response() = res;
        }
    }
    void configure(const xmlNode *ptr, bool test_only, const char *path) {}
private:
    Mode m_mode;
};

static int count(const std::string &s, const char *what)
{
    int n = 0;
    for (size_t pos = s.find(what); pos != std::string::npos;
         pos = s.find(what, pos + 1))
        n++;
    return n;
}

// Sends an SRU searchRetrieve for maximumRecords records and returns
// the body of the HTTP response.
static std::string sru_search(PresentBackend::Mode mode, int max_recs)
{
    mp::RouterChain router;
    mp::filter::SRUtoZ3950 sru;
    PresentBackend backend(mode);
    router.append(sru);
    router.append(backend);

    mp::odr odr;
    std::string uri = "http://localhost/Default?version=1.2"
        "&operation=searchRetrieve&query=x&maximumRecords="
        + mp::util::to_string(max_recs);
    mp::Package pack;
    Z_GDU *req = z_get_HTTP_Request_uri(odr, uri.c_str(), 0, 0);
    req->u.HTTP_Request->method = odr_strdup(odr, "GET");
    pack.request() = req;
    pack.router(router).move();

    Z_GDU *gdu = pack.response().get();
    BOOST_REQUIRE(gdu && gdu->which == Z_GDU_HTTP_Response);
    Z_HTTP_Response *hres = gdu->u.HTTP_Response;
    BOOST_REQUIRE_EQUAL(hres->code, 200);
    return std::string(hres->content_buf, hres->content_len);
}

// Checks that the body holds records 1 to n, in order, each with its
// own position and data.
static void check_records(const std::string &body, int n)
{
    BOOST_CHECK_EQUAL(count(body, "<zs:recordPosition>"), n);
    size_t pos = 0;
    for (int i = 1; i <= n; i++)
    {
        std::string data = "<r>p" + mp::util::to_string(i) + "</r>";
        std::string position = "<zs:recordPosition>"
            + mp::util::to_string(i) + "</zs:recordPosition>";
        size_t d = body.find(data, pos);
        BOOST_CHECK_MESSAGE(d != std::string::npos, "record " << i);
        if (d == std::string::npos)
            return;
        size_t p = body.find(position, d);
        BOOST_CHECK_MESSAGE(p != std::string::npos, "position " << i);
        if (p == std::string::npos)
            return;
        pos = p;
    }
}

BOOST_AUTO_TEST_CASE( test_filter_sru_to_z3950_present )
{
    check_records(sru_search(PresentBackend::Exact, 5), 5);
}

// A backend that returns part of each batch: sru_z3950 presents again
// for the rest, and the records collected so far must survive the
// growing of the record array.
BOOST_AUTO_TEST_CASE( test_filter_sru_to_z3950_present_partial )
{
    check_records(sru_search(PresentBackend::Partial, 5), 5);
    check_records(sru_search(PresentBackend::Partial, 17), 17);
}

// A backend that returns more records than requested must not make
// the response hold more than maximumRecords.
BOOST_AUTO_TEST_CASE( test_filter_sru_to_z3950_present_more )
{
    std::string body = sru_search(PresentBackend::More, 5);
    check_records(body, 5);
}

// A backend that returns no records must not make sru_z3950 send the
// same present again forever.
BOOST_AUTO_TEST_CASE( test_filter_sru_to_z3950_present_none )
{
    std::string body = sru_search(PresentBackend::None, 5);
    BOOST_CHECK_EQUAL(count(body, "<zs:recordPosition>"), 0);
}

// An XML record that is not octet-aligned is not read as one: it is
// returned as a surrogate diagnostic.
BOOST_AUTO_TEST_CASE( test_filter_sru_to_z3950_present_not_octet )
{
    std::string body = sru_search(PresentBackend::NotOctet, 2);
    BOOST_CHECK_EQUAL(count(body, "<zs:recordPosition>"), 2);
    BOOST_CHECK_EQUAL(count(body, "info:srw/diagnostic/1/67"), 2);
}

// Backend that records the target asked for in the init, and the
// socket limit of the origin; a search finds nothing.
class TargetBackend : public mp::filter::Base {
public:
    mutable int inits;
    mutable std::string target;
    mutable int max_sockets;
    TargetBackend() : inits(0), max_sockets(-1) {}
    void process(mp::Package &package) const
    {
        Z_GDU *gdu = package.request().get();
        if (!gdu || gdu->which != Z_GDU_Z3950)
            return;
        mp::odr odr;
        Z_APDU *apdu = gdu->u.z3950;
        if (apdu->which == Z_APDU_initRequest)
        {
            inits++;
            std::list<std::string> vhosts;
            mp::util::get_vhost_otherinfo(apdu->u.initRequest->otherInfo,
                                          vhosts);
            if (vhosts.size())
                target = vhosts.front();
            max_sockets = package.origin().get_max_sockets();
            package.response() = odr.create_initResponse(apdu, 0, 0);
        }
        else if (apdu->which == Z_APDU_searchRequest)
            package.response() = odr.create_searchResponse(apdu, 0, 0);
    }
    void configure(const xmlNode *ptr, bool test_only, const char *path) {}
};

// Sends an SRU searchRetrieve with the given extra parameters to
// sru_z3950 configured with conf; returns the body of the response.
static std::string sru_args(const char *conf, const char *args,
                            TargetBackend &backend)
{
    mp::RouterChain router;
    mp::filter::SRUtoZ3950 sru;
    xmlDocPtr doc = xmlParseMemory(conf, (int) strlen(conf));
    BOOST_REQUIRE(doc);
    sru.configure(xmlDocGetRootElement(doc), false, 0);
    xmlFreeDoc(doc);
    router.append(sru);
    router.append(backend);

    mp::odr odr;
    std::string uri = std::string("http://localhost/Default?version=1.2"
                                  "&operation=searchRetrieve&query=x&")
        + args;
    mp::Package pack;
    Z_GDU *req = z_get_HTTP_Request_uri(odr, uri.c_str(), 0, 0);
    req->u.HTTP_Request->method = odr_strdup(odr, "GET");
    pack.request() = req;
    pack.router(router).move();

    Z_GDU *gdu = pack.response().get();
    BOOST_REQUIRE(gdu && gdu->which == Z_GDU_HTTP_Response);
    Z_HTTP_Response *hres = gdu->u.HTTP_Response;
    BOOST_REQUIRE_EQUAL(hres->code, 200);
    return std::string(hres->content_buf, hres->content_len);
}

// x-target lets the client make metaproxy connect anywhere, so by
// default it is refused, and nothing is contacted.
BOOST_AUTO_TEST_CASE( test_filter_sru_to_z3950_x_target_refused )
{
    TargetBackend backend;
    std::string body = sru_args("<filter type=\"sru_z3950\"/>",
                                "x-target=otherhost:210/db", backend);
    BOOST_CHECK_MESSAGE(body.find("info:srw/diagnostic/1/8") !=
                        std::string::npos, body);
    BOOST_CHECK_MESSAGE(body.find("x-target") != std::string::npos, body);
    BOOST_CHECK_EQUAL(backend.inits, 0);
}

BOOST_AUTO_TEST_CASE( test_filter_sru_to_z3950_x_target_allowed )
{
    TargetBackend backend;
    std::string body = sru_args("<filter type=\"sru_z3950\">"
                                "<allow-x-target>true</allow-x-target>"
                                "</filter>",
                                "x-target=otherhost:210/db", backend);
    BOOST_CHECK_MESSAGE(body.find("info:srw/diagnostic") ==
                        std::string::npos, body);
    BOOST_CHECK_EQUAL(backend.inits, 1);
    BOOST_CHECK_EQUAL(backend.target, "otherhost:210");
}

// x-max-sockets is passed on only as a positive number; z3950_client
// uses it only to lower its own limit.
BOOST_AUTO_TEST_CASE( test_filter_sru_to_z3950_x_max_sockets )
{
    TargetBackend b1;
    sru_args("<filter type=\"sru_z3950\"/>", "x-max-sockets=3", b1);
    BOOST_CHECK_EQUAL(b1.max_sockets, 3);

    TargetBackend b2;
    sru_args("<filter type=\"sru_z3950\"/>", "x-max-sockets=-5", b2);
    BOOST_CHECK_EQUAL(b2.max_sockets, 0);

    TargetBackend b3;
    sru_args("<filter type=\"sru_z3950\"/>", "x-max-sockets=0", b3);
    BOOST_CHECK_EQUAL(b3.max_sockets, 0);
}

BOOST_AUTO_TEST_CASE( test_filter_sru_to_z3950_1 )
{
    try
    {
        mp::filter::SRUtoZ3950 f_sru_to_z3950;
    }
    catch ( ... ) {
        BOOST_CHECK (false);
    }
}

BOOST_AUTO_TEST_CASE( test_filter_sru_to_z3950_2 )
{
    try
    {
        mp::RouterChain router;

        mp::filter::SRUtoZ3950 f_sru_to_z3950;

        router.append(f_sru_to_z3950);

        //check_sru_to_z3950_init(router);
        //check_sru_to_z3950_search(router,
        //                           "@attrset Bib-1 @attr 1=4 the",
        //                           "@attrset Bib-1 @attr 1=4 the");

    }
    catch ( ... ) {
        BOOST_CHECK (false);
    }
}


// BOOST_AUTO_TEST_CASE( test_filter_sru_to_z3950_3 )
// {


//     try
//     {
//         mp::RouterChain router;


//         std::string xmlconf =
//             "<?xml version='1.0'?>\n"
//             "<filter xmlns='http://indexdata.com/metaproxy'\n"
//             "        id='qrw1' type='sru_to_z3950'>\n"
//             "</filter>\n"
//             ;

//         //std::cout << xmlconf  << std::endl;

//         // reading and parsing XML conf
//         xmlDocPtr doc = xmlParseMemory(xmlconf.c_str(), xmlconf.size());
//         BOOST_CHECK(doc);
//         xmlNode *root_element = xmlDocGetRootElement(doc);

//         // creating and configuring filter
//         mp::filter::SRUtoZ3950 f_sru_to_z3950;
//         f_sru_to_z3950.configure(root_element);

//         // remeber to free XML DOM
//         xmlFreeDoc(doc);

//         // add only filter to router
//         router.append(f_sru_to_z3950);

//         // start testing
//         check_sru_to_z3950_init(router);
//         check_sru_to_z3950_search(router,
//                                    "@attrset Bib-1 @attr 1=4 the",
//                                    "@attrset Bib-1 @attr 1=4 the");

//     }

//     catch (std::exception &e) {
//         std::cout << e.what() << "\n";
//         BOOST_CHECK (false);
//     }

//     catch ( ... ) {
//         BOOST_CHECK (false);
//     }
// }

/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */

