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
#include <errno.h>
#include <yazpp/socket-manager.h>

#if HAVE_UNISTD_H
#include <unistd.h>
#endif

#ifdef _WIN32
#include <winsock.h>
#endif

#if HAVE_SYS_SOCKET_H
#include <sys/socket.h>
#endif

#ifndef _WIN32
#include <netinet/in.h>
#endif
#include <string.h>

#include <iostream>
#include <stdexcept>

#include <metaproxy/util.hpp>
#include "pipe.hpp"

#define BOOST_TEST_MAIN
#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>

using namespace boost::unit_test;
namespace mp = metaproxy_1;

class Timer : public yazpp_1::ISocketObserver {
private:
    yazpp_1::ISocketObservable *m_obs;
    mp::Pipe m_pipe;
    bool m_data;
    bool m_timeout;
public:
    Timer(yazpp_1::ISocketObservable *obs, int duration);
    void socketNotify(int event);
    bool timeout() { return m_timeout; };
    bool data() { return m_data; };
};


Timer::Timer(yazpp_1::ISocketObservable *obs,
                                 int duration) :
    m_obs(obs), m_pipe(9122), m_data(false), m_timeout(false)
{
    obs->addObserver(m_pipe.read_fd(), this);
    obs->maskObserver(this, yazpp_1::SOCKET_OBSERVE_READ);
    obs->timeoutObserver(this, duration);
#ifdef _WIN32
    int r = send(m_pipe.write_fd(), "", 1, 0);
#else
    int r = write(m_pipe.write_fd(), "", 1);
#endif
    if (r == -1)
    {
        std::cout << "Error write: "<< strerror(errno) << std::endl;
    }
    BOOST_CHECK_EQUAL(r, 1);
}

void Timer::socketNotify(int event)
{
    if (event & yazpp_1::SOCKET_OBSERVE_READ)
    {
        m_data = true;
        char buf[3];
#ifdef _WIN32
        int r = recv(m_pipe.read_fd(), buf, 1, 0);
#else
        int r = read(m_pipe.read_fd(), buf, 1);
#endif
        if (r == -1)
        {
            std::cout << "Error read: "<< strerror(errno) << std::endl;
        }
    }
    else if (event & yazpp_1::SOCKET_OBSERVE_TIMEOUT)
    {
        m_timeout = true;
        m_obs->deleteObserver(this);
    }
}

BOOST_AUTO_TEST_CASE( test_pipe_1 )
{
    yazpp_1::SocketManager mySocketManager;

    Timer t(&mySocketManager, 1);

    while (mySocketManager.processEvent() > 0)
        if (t.timeout())
            break;
    BOOST_CHECK(t.timeout());
    BOOST_CHECK(t.data());
}

#ifdef _WIN32
typedef int socklen_t;
static void close_socket(int s) { closesocket(s); }
#else
static void close_socket(int s) { close(s); }
#endif

// The port given to Pipe used to be bound on Windows, so a port in
// use by something else made it fail. It must work while the port it
// is given is taken.
BOOST_AUTO_TEST_CASE( test_pipe_port_in_use )
{
#ifdef _WIN32
    WSADATA wsaData;
    BOOST_REQUIRE(WSAStartup(MAKEWORD(2, 0), &wsaData) == 0);
#endif
    int s = (int) socket(AF_INET, SOCK_STREAM, 0);
    BOOST_REQUIRE(s >= 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = 0;
    BOOST_REQUIRE(bind(s, (struct sockaddr *) &addr, sizeof(addr)) == 0);
    BOOST_REQUIRE(listen(s, 1) == 0);
    socklen_t len = sizeof(addr);
    BOOST_REQUIRE(getsockname(s, (struct sockaddr *) &addr, &len) == 0);
    int port = ntohs(addr.sin_port);
    BOOST_REQUIRE(port > 0);

    {
        mp::Pipe pipe(port);
        char buf[1];
#ifdef _WIN32
        BOOST_CHECK_EQUAL(send(pipe.write_fd(), "x", 1, 0), 1);
        BOOST_CHECK_EQUAL(recv(pipe.read_fd(), buf, 1, 0), 1);
#else
        BOOST_CHECK_EQUAL(write(pipe.write_fd(), "x", 1), 1);
        BOOST_CHECK_EQUAL(read(pipe.read_fd(), buf, 1), 1);
#endif
        BOOST_CHECK_EQUAL(buf[0], 'x');
    }
    close_socket(s);
#ifdef _WIN32
    WSACleanup();
#endif
}

/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */

