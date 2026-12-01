# Vendored: Loam's delivery wire

From github.com/vpavlin/loam-basecamp, commit efaeaec (branch feat/delivery-transport-header),
`core/include/loam/`. Previously 87b2acd (loam_core 0.7.4); efaeaec changes only delivery_transport.hpp:
the peerless watchdog also re-dials a node that never had peers (2x peerlessSeconds; a node started
offline never re-dials on delivery < v0.40, and an Edge node has no connectivity loop), and waits 3x on
an ADOPTED node so two modules on one node don't take turns restarting it.

- delivery_transport.hpp (LOAM_DELIVERY_WIRE_VERSION 1)
- segment_compat.hpp

Copied here from whisperbox_core (same commit). Used by morpheus_bridge_core: delivery_module directly, on the same
wire as loam_core and the Loam phones. Don't edit here: change it upstream (with the shared vectors in
core/test/delivery_vectors.json), then copy both files again and update this commit.

**Local change (morpheus_bridge_core 0.2.0, 2026-12-01):** the logos.test `entryNodes` replaced by the 12 addresses after the fleet key rotation of 2026-11-27. Port upstream.
