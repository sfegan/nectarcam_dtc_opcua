# Releasing

Maintainer notes for publishing changes and releases.

## Mirror to CTA GitLab

```bash
git push cta_gitlab main
```

## Create a GitHub release

Tag the commit with a version number of the form `vX.Y.Z` and push the tag:

```bash
git tag v1.0.6
git push origin v1.0.6
```

Pushing a `v*` tag runs the `Build ARM5 Server` GitHub Actions workflow
(`.github/workflows/build-arm5.yml`), which cross-compiles `l2tcp_server` and
`l2trig_direct_client` and:

- creates a GitHub release for the tag with both binaries attached, and
- updates the `latest` release with the same binaries, which is what the
  download commands in the README fetch.

If the TCP message layouts change, bump the protocol version in both places,
`L2TCP_PROTOCOL_VERSION` in `l2tcp_server/l2tcp_protocol.h` and
`L2TriggerSystem.PROTOCOL_VERSION` in `l2trig_api.py`, and upgrade the bridge
and the ARM server together: the bridge refuses to talk to a server with a
different protocol version.
