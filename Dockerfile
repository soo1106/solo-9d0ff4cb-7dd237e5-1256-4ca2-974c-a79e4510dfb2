# syntax=docker/dockerfile:1
# Two-stage build: compile the C++17 solver, then ship a slim Flask runtime.

FROM python:3.12-slim AS solver-build

RUN apt-get update \
    && apt-get install -y --no-install-recommends g++ make \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /build
COPY solver/ ./solver/
RUN make -C solver release

# ---------------- runtime ----------------
FROM python:3.12-slim AS runtime

ENV PYTHONUNBUFFERED=1 \
    PYTHONDONTWRITEBYTECODE=1 \
    HEAT_SOLVER_BIN=/app/solver/build/heat_solver \
    PORT=8000

WORKDIR /app

COPY requirements.txt ./
RUN pip install --no-cache-dir -r requirements.txt

COPY app/ ./app/
COPY --from=solver-build /build/solver/build/heat_solver /app/solver/build/heat_solver

EXPOSE 8000

# The Flask dev server is sufficient for the trial page; the image also ships
# the source tree so `docker compose exec` can rebuild/inspect if desired.
CMD ["python", "app/server.py"]
