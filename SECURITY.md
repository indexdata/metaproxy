# Security policy

## Reporting a vulnerability

Please do not report security vulnerabilities in public GitHub issues,
pull requests, or mailing lists.

Report them privately in one of these ways:

- Use GitHub's private vulnerability reporting:
  the **Security** tab of this repository, then **Report a vulnerability**.
- Email the security contacts: adam@indexdata.com and jakub@indexdata.com.

Please include:

- the affected version or commit,
- a description of the problem and its impact,
- steps or input to reproduce it, ideally a small proof of concept,
- whether the issue is reachable by a remote client or server peer.

We aim to acknowledge a report within 5 working days and to keep you
informed while we work on a fix. We coordinate disclosure with the
reporter and publish fixes as GitHub security advisories and in the
release notes.

## Supported versions

Security fixes are made on the `master` branch and released in the next
version. Older releases do not receive backported fixes.

## Scope

The project's threat model is described in
[`.oss-scanner/threat_model.md`](.oss-scanner/threat_model.md). In short:
data received from remote peers (clients and servers) is untrusted;
local configuration and command-line input are trusted.
