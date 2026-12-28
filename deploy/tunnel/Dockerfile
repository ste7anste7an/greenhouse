FROM python:3.13-alpine
WORKDIR /app
RUN pip install --no-cache-dir 'aiohttp==3.14.5'
COPY relay.py .
USER 65534:65534
CMD ["python", "-B", "relay.py"]
