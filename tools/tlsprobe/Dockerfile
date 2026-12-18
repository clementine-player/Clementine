FROM ubuntu:26.10
RUN apt-get update && apt-get install -y --no-install-recommends openssl python3 && rm -rf /var/lib/apt/lists/*
COPY refserver.sh /refserver.sh
ENTRYPOINT ["/bin/bash", "/refserver.sh"]
