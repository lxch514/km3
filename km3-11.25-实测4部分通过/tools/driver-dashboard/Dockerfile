# Offline runtime adaptation after vibestart-cli@0.2.0 add docker.
# Build with --build-context runtime-material=<verified ignored runtime context>; no registry frontend/pulls.
FROM ubuntu@sha256:0e0a0fc6d18feda9db1590da249ac93e8d5abfea8f4c3c0c849ce512b5ef8982 AS runtime
WORKDIR /app
ENV NODE_ENV=production DEPLOYMENT_MODE=container HOST=0.0.0.0 PORT=4631 DATABASE_URL=/data/dashboard.sqlite

COPY --from=runtime-material /node /usr/local/bin/node
COPY --from=runtime-material /LICENSE.node /usr/share/doc/km3-node/LICENSE
COPY --from=runtime-material /libatomic.so.1.2.0 /usr/local/lib/libatomic.so.1
COPY --from=runtime-material /copyright.libatomic /usr/share/doc/km3-libatomic/copyright
COPY --from=runtime-material /SHA256SUMS /usr/share/doc/km3-runtime/SHA256SUMS
COPY --chown=0:0 apps/server/dist/ ./dist/
ENV LD_LIBRARY_PATH=/usr/local/lib

RUN sha256sum --check /usr/share/doc/km3-runtime/SHA256SUMS \
    && test "$(node --version)" = v26.13.0 \
    && test -f dist/public/index.html && test -d dist/public/assets \
    && mkdir /data && chown 10001:10001 /data && chmod 0700 /data

USER 10001:10001
VOLUME /data
EXPOSE 4631
HEALTHCHECK --interval=15s --timeout=3s --start-period=10s --retries=3 \
  CMD ["node","-e","fetch(\"http://127.0.0.1:4631/api/health\").then(async r=>{const x=await r.json();process.exit(r.ok&&x.identity===\"km3-driver-dashboard\"&&x.status===\"ok\"?0:1)},()=>process.exit(1))"]
CMD ["node", "dist/index.mjs"]
