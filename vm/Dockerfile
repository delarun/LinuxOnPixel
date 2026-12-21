# QEMU для ARM64 и инструменты сборки образа. На сам ПК ничего не ставится.
FROM archlinux:latest
RUN pacman -Syu --noconfirm --needed qemu-system-aarch64 qemu-img \
        qemu-hw-display-virtio-gpu qemu-hw-display-virtio-gpu-pci \
        edk2-aarch64 e2fsprogs libarchive socat openssh curl netpbm \
    && pacman -Scc --noconfirm
