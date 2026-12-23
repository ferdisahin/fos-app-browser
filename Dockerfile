# The newest Debian, because an engine for the web has to be up to date: docker build --platform linux/arm64 -t fos-browser-build .
FROM debian:sid-slim
RUN printf 'APT::Install-Recommends "0";\nAcquire::Languages "none";\n' > /etc/apt/apt.conf.d/90fos \
 && apt-get update && apt-get install -y make gcc pkg-config python3 squashfs-tools libwpewebkit-2.0-1 libwpewebkit-2.0-dev libgstreamer-plugins-base1.0-dev \
    gstreamer1.0-plugins-base gstreamer1.0-plugins-good gstreamer1.0-plugins-bad gstreamer1.0-libav gstreamer1.0-alsa gstreamer1.0-gl gstreamer1.0-tools \
    libgl1-mesa-dri libegl-mesa0 libgles2 fonts-dejavu-core fonts-noto-core ca-certificates glib-networking && apt-get clean
