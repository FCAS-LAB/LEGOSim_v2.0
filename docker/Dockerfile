# Match the available development image: GCC 7, Python 2/3, CUDA 11.3.
ARG LEGOSIM_V2_BASE_IMAGE=nvidia/cuda:11.3.1-devel-ubuntu18.04
FROM ${LEGOSIM_V2_BASE_IMAGE}
ENV DEBIAN_FRONTEND=noninteractive LANG=C.UTF-8 LC_ALL=C.UTF-8
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential make git pkg-config ca-certificates wget curl unzip bzip2 xz-utils file \
    python2.7 python2.7-dev python3 python3-dev python3-pip python3-setuptools \
    m4 bison flex doxygen graphviz xutils-dev \
    libsqlite3-dev zlib1g-dev libbz2-dev libboost-all-dev libzmq3-dev libelf-dev \
    libgl1-mesa-dev libglu1-mesa-dev \
 && rm -rf /var/lib/apt/lists/*
RUN ln -sf /usr/bin/python2.7 /usr/bin/python \
 && ln -sf /usr/bin/python2.7 /usr/bin/python2 \
 && python3 -m pip install --no-cache-dir 'pip==21.3.1' \
 && python3 -m pip install --no-cache-dir 'cmake==3.27.9'
ENV CUDA_INSTALL_PATH=/usr/local/cuda PATH=/usr/local/cuda/bin:${PATH}
WORKDIR /workspace/sim
CMD ["/bin/bash"]
