# TOOLS_IMAGE is the ID returned by tools/tv-build/run.sh --tools --image.
ARG TOOLS_IMAGE
FROM ${TOOLS_IMAGE}
# The parent image configures the repository's dated Debian snapshot and APT
# verifies its signed metadata and package digests.
RUN apt-get -o Acquire::Retries=3 update && \
    apt-get install -y --no-install-recommends chromium && \
    rm -rf /var/lib/apt/lists/*
