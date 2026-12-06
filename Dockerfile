ARG GUEST_PLATFORM=linux/amd64
FROM --platform=${GUEST_PLATFORM} alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f AS guest
RUN apk add --no-cache --no-scripts linux-virt mosquitto-clients cpio kmod
COPY --chmod=755 guest/init.sh /init
COPY guest/samples.jsonl /samples.jsonl
RUN set -eu; set -o pipefail; \
    mkdir /vm; \
    cp /boot/vmlinuz-virt /vm/vmlinuz; \
    depmod "$(basename /lib/modules/*)"; \
    cp /lib/apk/db/installed /vm/guest-installed-packages.txt; \
    find bin sbin lib usr init samples.jsonl -xdev -print0 \
      | cpio --null -o -H newc \
      | gzip -c -9 > /vm/initramfs.cpio.gz

FROM alpine:3.24@sha256:f59abe656b692d901e184be3445e084786602108599d2a51d229c0f5a48c71bf
RUN apk add --no-cache python3 qemu-system-x86_64 mosquitto mosquitto-clients netcat-openbsd
WORKDIR /demo
COPY --from=guest /vm ./vm
COPY check.py ./
COPY guest/samples.jsonl ./guest/samples.jsonl
COPY --chmod=755 container-entry.sh ./
USER 65534:65534
ENTRYPOINT ["/demo/container-entry.sh"]
