# Окружение сборки ядра Pixel 10a: на самом ПК нет bc, поэтому собираем в контейнере.
FROM archlinux:latest
RUN pacman -Syu --noconfirm --needed base-devel git python bc bison flex openssl libelf kmod zstd cpio lz4 \
        pahole curl unzip rsync dtc inetutils qemu-system-aarch64 dpkg util-linux ubuntu-keyring gnupg python-pexpect \
    && pacman -Scc --noconfirm
# pixelinux сверяет подпись Ubuntu Base по /usr/share/keyrings/ubuntu-archive-keyring.gpg; в Ubuntu
# этот файл содержит и ключ CD-образов, в пакете Arch ключ лежит отдельно. Кладём оба в один файл.
RUN cat /usr/share/keyrings/ubuntu-cdimage-keyring.gpg >> /usr/share/keyrings/ubuntu-archive-keyring.gpg
