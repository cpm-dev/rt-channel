# Linux toolchain for running the CI checks locally. Use scripts/docker_check.sh.
# Same OS, compiler and linter versions as .github/workflows/ci.yml; the source is mounted, not copied.
FROM ubuntu:24.04

RUN apt-get update \
 && apt-get install -y --no-install-recommends ca-certificates cmake g++ git make pipx \
 && rm -rf /var/lib/apt/lists/*

ENV PIPX_HOME=/opt/pipx PIPX_BIN_DIR=/usr/local/bin
RUN pipx install clang-format==18.1.3 \
 && pipx install 'clang-tidy~=19.1'

WORKDIR /src
ENTRYPOINT ["/src/scripts/ci_checks.sh"]
