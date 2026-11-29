# Monocypher

[Monocypher](https://monocypher.org) 4.0.2, the cryptography under
MicroGoose's SSH server (`mg_ssh.c`): X25519, Ed25519, ChaCha20 and
Poly1305. Its licence is in `LICENCE.md`: 2-clause BSD or CC0, at your
choice.

The files are copied unchanged from the 4.0.2 tag of
<https://github.com/LoupVaillant/Monocypher> (commit 0d85f98c9d9b), from
`src/` and `src/optional/`:

| File | SHA-256 |
|---|---|
| monocypher.c | 2d11099891e01e51b50ae2f5fe865b554e25c79d1ec252741356d36a1eab4f68 |
| monocypher-ed25519.c | 06e7bb06510ba1788c9063dff4e57f248c123ad1babbb6227c92c8cb0b75221e |

To update, copy the same files from a newer tag, update the table and the
version in `NOTICE`, and run `tests/test_ssh.py`.
