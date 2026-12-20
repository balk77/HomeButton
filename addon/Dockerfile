ARG BUILD_FROM=ghcr.io/home-assistant/base:latest
FROM --platform=$BUILDPLATFORM node:20-alpine AS frontend-builder
WORKDIR /build
COPY . /tmp/src
RUN if [ -f /tmp/src/frontend/package.json ]; then \
      cp /tmp/src/frontend/package*.json ./ && \
      npm ci && \
      cp -r /tmp/src/frontend/. ./ && \
      npm run build; \
    else \
      mkdir -p /build/dist; \
    fi

FROM $BUILD_FROM
WORKDIR /opt/openbutton

RUN apk add --no-cache python3 py3-pip py3-pillow py3-cffi cairo gdk-pixbuf pango ttf-dejavu
COPY requirements.txt .
RUN apk add --no-cache --virtual .build-deps gcc musl-dev python3-dev libffi-dev && \
    python3 -m venv --system-site-packages /opt/venv && \
    /opt/venv/bin/pip install --no-cache-dir -r requirements.txt && \
    apk del .build-deps

COPY app/ ./app/
COPY firmware/ ./firmware/
COPY --from=frontend-builder /build/dist ./frontend/dist
COPY rootfs/ /
RUN chmod a+x /etc/s6-overlay/s6-rc.d/openbutton/run
