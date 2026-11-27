# devkitARM plus CTRPluginFramework and 3gxtool, for the Luma plugin in plugin/,
# and curl, mbedtls and json-c for the app's Friends tab.
FROM devkitpro/devkitarm:latest
RUN printf '\n[thepixellizeross-lib]\nServer = https://thepixellizeross.gitlab.io/packages/any\nSigLevel = Optional\n\n[thepixellizeross-linux]\nServer = https://thepixellizeross.gitlab.io/packages/x86_64/linux\nSigLevel = Optional\n' >> /opt/devkitpro/pacman/etc/pacman.conf \
 && dkp-pacman -Sy --noconfirm --needed libctrpf 3gxtool 3ds-curl 3ds-mbedtls 3ds-libjson-c \
 && dkp-pacman -Scc --noconfirm
