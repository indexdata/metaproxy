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

#include "filter_cgi.hpp"
#include <metaproxy/package.hpp>
#include <metaproxy/util.hpp>
#include "gduutil.hpp"
#include <yaz/zgdu.h>
#include <yaz/log.h>

#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <errno.h>
#include <string.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <dirent.h>
#include <time.h>
#include <yaz/poll.h>
#include <sstream>
#include <vector>

extern char **environ;

#include "config.hpp"

namespace mp = metaproxy_1;
namespace yf = mp::filter;

namespace metaproxy_1 {
    namespace filter {
        class CGI::Exec {
            friend class Rep;
            friend class CGI;
            std::string path;
            std::string program;
        };
        class CGI::Rep {
            friend class CGI;
            std::list<CGI::Exec> exec_map;
            std::map<std::string,std::string> env_map;
            std::map<pid_t,pid_t> children;
            boost::mutex m_mutex;
            std::string documentroot;
            void prepare(Z_HTTP_Request *hreq, const CGI::Exec *exec,
                         std::string &dir, std::string &file,
                         std::vector<std::string> &env) const;
        public:
            ~Rep();
        };
    }
}

yf::CGI::CGI() : m_p(new Rep)
{

}

yf::CGI::Rep::~Rep()
{
    std::map<pid_t,pid_t>::const_iterator it;
    boost::mutex::scoped_lock lock(m_mutex);

    // each child runs in a process group of its own
    for (it = children.begin(); it != children.end(); it++)
        kill(-it->second, SIGTERM);
}

yf::CGI::~CGI()
{
}

// Makes what the CGI program needs: the directory, relative to the
// document root, and file to run, and its environment. This is done
// before fork: the child of a threaded process may only make
// async-signal-safe calls, so it cannot allocate memory.
void yf::CGI::Rep::prepare(Z_HTTP_Request *hreq, const CGI::Exec *it,
                           std::string &dir, std::string &file,
                           std::vector<std::string> &env) const
{
    const char *path_cstr = hreq->path;
    std::string path(path_cstr);
    std::string script_name(path, 0, it->path.length());
    std::string rest(path, it->path.length());
    std::string query_string;
    std::string path_info;
    size_t qpos = rest.find('?');
    if (qpos == std::string::npos)
        path_info = rest;
    else
    {
        query_string.assign(rest, qpos + 1, std::string::npos);
        path_info.assign(rest, 0, qpos);
    }
    // the environment of metaproxy, with these set
    std::map<std::string,std::string> vars;
    char **ep;
    for (ep = environ; *ep; ep++)
    {
        const char *eq = strchr(*ep, '=');
        if (eq)
            vars[std::string(*ep, eq - *ep)] = eq + 1;
    }
    vars["REQUEST_METHOD"] = hreq->method;
    vars["REQUEST_URI"] = path_cstr;
    vars["SCRIPT_NAME"] = script_name;
    vars["PATH_INFO"] = path_info;
    vars["QUERY_STRING"] = query_string;
    const char *v;
    v = z_HTTP_header_lookup(hreq->headers, "Cookie");
    if (v)
        vars["HTTP_COOKIE"] = v;
    v = z_HTTP_header_lookup(hreq->headers, "User-Agent");
    if (v)
        vars["HTTP_USER_AGENT"] = v;
    v = z_HTTP_header_lookup(hreq->headers, "Accept");
    if (v)
        vars["HTTP_ACCEPT"] = v;
    v = z_HTTP_header_lookup(hreq->headers, "Accept-Encoding");
    if (v)
        vars["HTTP_ACCEPT_ENCODING"] = v;
    vars["DOCUMENT_ROOT"] = documentroot;
    vars["GATEWAY_INTERFACE"] = "CGI/1.1";

    v = z_HTTP_header_lookup(hreq->headers, "Content-Type");
    if (v)
    {
        char tmp[40];
        snprintf(tmp, sizeof tmp, "%d", hreq->content_len);
        vars["CONTENT_LENGTH"] = tmp;
        vars["CONTENT_TYPE"] = v;
    }
    // apply user-defined environment
    std::map<std::string,std::string>::const_iterator it_e;
    for (it_e = env_map.begin(); it_e != env_map.end(); it_e++)
        vars[it_e->first] = it_e->second;
    for (it_e = vars.begin(); it_e != vars.end(); it_e++)
        env.push_back(it_e->first + "=" + it_e->second);

    // The program runs in its directory, which may be relative to the
    // document root.
    size_t slash = it->program.rfind('/');
    if (slash == std::string::npos)
        file = it->program;
    else
    {
        dir.assign(it->program, 0, slash == 0 ? 1 : slash);
        file.assign(it->program, slash + 1, std::string::npos);
    }
}

#if !HAVE_CLOSEFROM
// Without closefrom, the child closes descriptors one by one, up to
// this bound. The limit on open files may have been lowered after
// higher descriptors were opened, so it is the highest descriptor open,
// where the system tells, and at least the limit.
static long fd_bound()
{
    long bound = sysconf(_SC_OPEN_MAX);
    if (bound < 0)
        bound = 1024;
    const char *dirs[] = { "/proc/self/fd", "/dev/fd", 0 };
    for (int i = 0; dirs[i]; i++)
    {
        DIR *d = opendir(dirs[i]);
        if (!d)
            continue;
        long highest = -1;
        struct dirent *e;
        while ((e = readdir(d)))
        {
            char *end;
            long fd = strtol(e->d_name, &end, 10);
            if (end != e->d_name && *end == '\0' && fd > highest)
                highest = fd;
        }
        closedir(d);
        // /dev/fd may show standard input, output and error only
        if (highest > 2)
            return highest + 1 > bound ? highest + 1 : bound;
    }
#if HAVE_GETRLIMIT
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0 &&
        rl.rlim_max != RLIM_INFINITY && (long) rl.rlim_max > bound)
        bound = (long) rl.rlim_max;
#endif
    return bound;
}
#endif

// In the child: runs the CGI program with in as standard input and out
// as standard output, and no other descriptors open but standard error,
// in a process group of its own. Only async-signal-safe calls.
static void exec_child(int in, int out, long max_fd, const char *root,
                       const char *dir, const char *file,
                       char *const argv[], char *const envp[])
{
    setpgid(0, 0);
    // out of the way of 0 and 1, which they might be
    in = fcntl(in, F_DUPFD, 3);
    out = fcntl(out, F_DUPFD, 3);
    if (in == -1 || out == -1 || dup2(in, 0) == -1 || dup2(out, 1) == -1)
        _exit(127);
#if HAVE_CLOSEFROM
    (void) max_fd;
    closefrom(3);
#else
    for (int fd = 3; fd < max_fd; fd++)
        close(fd);
#endif
    if (chdir(root) == -1)
        _exit(127);
    if (*dir && chdir(dir) == -1)
        _exit(127);
    execve(file, argv, envp);
    _exit(127);
}

// Whether the CGI child has exited, waiting up to a second for it. It
// is not reaped, so that its process group cannot go to another
// process while it is still signaled.
static bool child_exits(pid_t pid)
{
    for (int i = 0; i < 100; i++)
    {
        siginfo_t info;
        memset(&info, 0, sizeof info);
        if (waitid(P_PID, pid, &info, WEXITED | WNOHANG | WNOWAIT) == -1)
        {
            if (errno != EINTR)
                return true;  // not our child any more
        }
        else if (info.si_pid == pid)
            return true;
        usleep(10000);
    }
    return false;
}

// Waits for the CGI child to exit. Unless kill_now is set, it gets a
// second for that, and the processes it started are left alone. If it
// does not exit, its process group, which holds those processes too,
// is sent SIGTERM, and a second later SIGKILL, also if the child itself
// has exited by then: a process that ignores SIGTERM must not live on.
// So a program that does not exit cannot hold the thread.
static void reap_child(pid_t pid, bool kill_now)
{
    if (kill_now || !child_exits(pid))
    {
        kill(-pid, SIGTERM);
        child_exits(pid);
        kill(-pid, SIGKILL);
    }
    int status;
    while (waitpid(pid, &status, 0) == -1 && errno == EINTR)
        ;
}

// Writes to the socket of the CGI program's standard input. If the
// program has exited, this fails with EPIPE instead of raising
// SIGPIPE.
static ssize_t send_nosignal(int fd, const char *buf, size_t len)
{
#ifdef MSG_NOSIGNAL
    return send(fd, buf, len, MSG_NOSIGNAL);
#else
    return send(fd, buf, len, 0);  // SO_NOSIGPIPE is set
#endif
}

void yf::CGI::process(mp::Package &package) const
{
    Z_GDU *zgdu_req = package.request().get();
    Z_GDU *zgdu_res = 0;

    if (!zgdu_req || zgdu_req->which != Z_GDU_HTTP_Request)
    {
        package.move();
        return;
    }
    std::list<CGI::Exec>::const_iterator it;
    metaproxy_1::odr odr;
    Z_HTTP_Request *hreq = zgdu_req->u.HTTP_Request;
    const char *path_cstr = hreq->path;
    for (it = m_p->exec_map.begin(); it != m_p->exec_map.end(); it++)
    {
        if (strncmp(it->path.c_str(), path_cstr, it->path.length()) == 0)
        {
            std::string dir, file;
            std::vector<std::string> env;
            m_p->prepare(hreq, &(*it), dir, file, env);
            std::vector<char *> envp;
            for (size_t i = 0; i < env.size(); i++)
                envp.push_back(const_cast<char *>(env[i].c_str()));
            envp.push_back(0);
            char *argv[2];
            argv[0] = const_cast<char *>(file.c_str());
            argv[1] = 0;
#if HAVE_CLOSEFROM
            long max_fd = 0;
#else
            long max_fd = fd_bound();
#endif

            // The request goes through a socket, so that writing to a
            // program that has exited does not raise SIGPIPE.
            int fds_request[2];
            if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds_request) == -1)
            {
                package.response() = odr.create_HTTP_Response(
                    package.session(), hreq, 500);
                return;
            }
#if !defined(MSG_NOSIGNAL) && defined(SO_NOSIGPIPE)
            int on = 1;
            setsockopt(fds_request[1], SOL_SOCKET, SO_NOSIGPIPE,
                       &on, sizeof on);
#endif
            int fds_response[2];
            if (pipe(fds_response) == -1)
            {
                close(fds_request[0]);
                close(fds_request[1]);
                package.response() = odr.create_HTTP_Response(
                    package.session(), hreq, 500);
                return;
            }
            pid_t pid = ::fork();
            if (pid == 0)
                exec_child(fds_request[0], fds_response[1], max_fd,
                           m_p->documentroot.c_str(), dir.c_str(),
                           file.c_str(), argv, &envp[0]);
            // also here, so that the group exists before it is signaled
            if (pid > 0)
                setpgid(pid, pid);
            close(fds_request[0]);
            close(fds_response[1]);
            if (pid == -1)
            {
                close(fds_request[1]);
                close(fds_response[0]);
                package.response() = odr.create_HTTP_Response(
                    package.session(), hreq, 500);
                return;
            }
            {
                boost::mutex::scoped_lock lock(m_p->m_mutex);
                m_p->children[pid] = pid;
            }
            mp::wrbuf w;
            wrbuf_puts(w, "HTTP/1.1 200 OK\r\n");
            fcntl(fds_response[0], F_SETFL, O_NONBLOCK);
            fcntl(fds_request[1], F_SETFL, O_NONBLOCK);
            int no_write = 0;
            bool timed_out = false;
            // the program is ended if it writes nothing for this long
            const int output_timeout = 60;
            time_t last_output = time(0);
            if (hreq->content_len <= 0)
                shutdown(fds_request[1], SHUT_WR);  // no input
            while (1)
            {
                int num = 1;
                struct yaz_poll_fd fds[2];
                fds[0].fd = fds_response[0];
                fds[0].input_mask = yaz_poll_read;
                if (no_write < hreq->content_len)
                {
                    fds[1].fd = fds_request[1];
                    fds[1].input_mask = yaz_poll_write;
                    num = 2;
                }
                // Only output counts: a program that reads its input
                // slowly must still answer in time.
                int left = output_timeout - (int) (time(0) - last_output);
                if (left <= 0)
                {
                    timed_out = true;
                    break;
                }
                int r = yaz_poll(fds, num, left, 0);
                if (r == 0)
                    continue;
                if (r < 0)
                {
                    if (errno == EINTR)
                        continue;
                    break;
                }
                if (fds[0].output_mask & (yaz_poll_read|yaz_poll_except))
                {
                    char buf[512];
                    ssize_t rd = read(fds_response[0], buf, sizeof buf);
                    if (rd == 0)
                        break;
                    if (rd < 0)
                    {
                        if (errno == EAGAIN || errno == EINTR)
                            continue;
                        break;
                    }
                    wrbuf_write(w, buf, rd);
                    last_output = time(0);
                }
                if (num == 2 &&
                    fds[1].output_mask & (yaz_poll_write|yaz_poll_except))
                {
                    ssize_t wd = send_nosignal(
                        fds_request[1], hreq->content_buf + no_write,
                        hreq->content_len - no_write);
                    if (wd > 0)
                        no_write += wd;
                    else if (wd < 0 && errno != EAGAIN && errno != EINTR)
                    {
                        // The program does not read the rest; its
                        // output may still come.
                        no_write = hreq->content_len;
                    }
                    if (no_write >= hreq->content_len)
                        shutdown(fds_request[1], SHUT_WR);
                }
            }
            close(fds_request[1]);
            close(fds_response[0]);
            reap_child(pid, timed_out);
            {
                boost::mutex::scoped_lock lock(m_p->m_mutex);
                m_p->children.erase(pid);
            }
            if (timed_out)
            {
                package.response() = odr.create_HTTP_Response(
                    package.session(), hreq, 504);
                return;
            }
            ODR dec = odr_createmem(ODR_DECODE);
            odr_setbuf(dec, const_cast<char *>(w.buf()), w.len(), 0);
            int r = z_GDU(dec, &zgdu_res, 0, 0);
            if (r && zgdu_res)
            {
                package.response() = zgdu_res;
            }
            else
            {
                zgdu_res = odr.create_HTTP_Response(
                    package.session(), zgdu_req->u.HTTP_Request, 400);
                Z_HTTP_Response *hres = zgdu_res->u.HTTP_Response;
                z_HTTP_header_add(odr, &hres->headers,
                                  "Content-Type", "text/plain");
                hres->content_buf =
                    odr_strdup(odr, "Invalid script from script");
                hres->content_len = strlen(hres->content_buf);
                package.response() = zgdu_res;
            }
            odr_destroy(dec);
            return;
        }
    }
    package.move();
}

void yf::CGI::configure(const xmlNode *ptr, bool test_only, const char *path)
{
    yaz_log(YLOG_LOG, "cgi::configure path=%s", path);
    for (ptr = ptr->children; ptr; ptr = ptr->next)
    {
        if (ptr->type != XML_ELEMENT_NODE)
            continue;
        if (!strcmp((const char *) ptr->name, "map"))
        {
            CGI::Exec exec;

            const struct _xmlAttr *attr;
            for (attr = ptr->properties; attr; attr = attr->next)
            {
                if (!strcmp((const char *) attr->name,  "path"))
                    exec.path = mp::xml::get_text(attr->children);
                else if (!strcmp((const char *) attr->name, "exec"))
                    exec.program = mp::xml::get_text(attr->children);
                else
                    throw mp::filter::FilterException
                        ("Bad attribute "
                         + std::string((const char *) attr->name)
                         + " in cgi section");
            }
            m_p->exec_map.push_back(exec);
        }
        else if (!strcmp((const char *) ptr->name, "env"))
        {
            std::string name, value;

            const struct _xmlAttr *attr;
            for (attr = ptr->properties; attr; attr = attr->next)
            {
                if (!strcmp((const char *) attr->name,  "name"))
                    name = mp::xml::get_text(attr->children);
                else if (!strcmp((const char *) attr->name, "value"))
                    value = mp::xml::get_text(attr->children);
                else
                    throw mp::filter::FilterException
                        ("Bad attribute "
                         + std::string((const char *) attr->name)
                         + " in cgi section");
            }
            if (name.length() > 0)
                m_p->env_map[name] = value;
        }
        else if (!strcmp((const char *) ptr->name, "documentroot"))
        {
            m_p->documentroot = path;
        }
        else
        {
            throw mp::filter::FilterException("Bad element "
                                               + std::string((const char *)
                                                             ptr->name));
        }
    }
    if (m_p->documentroot.length() == 0)
        m_p->documentroot = ".";
}

static mp::filter::Base* filter_creator()
{
    return new mp::filter::CGI;
}

extern "C" {
    struct metaproxy_1_filter_struct metaproxy_1_filter_cgi = {
        0,
        "cgi",
        filter_creator
    };
}


/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */
