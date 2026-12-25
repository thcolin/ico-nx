# The build image: devkitPro's public one, at the version the port was played with, and Rust for the translator.
# From the repository's root:
#   docker build -t ico-nx tools/docker
FROM rust:1-slim-bookworm AS rust

FROM devkitpro/devkita64:20260219
COPY --from=rust /usr/local/rustup /usr/local/rustup
COPY --from=rust /usr/local/cargo/bin /usr/local/cargo/bin
ENV RUSTUP_HOME=/usr/local/rustup PATH=/usr/local/cargo/bin:$PATH
