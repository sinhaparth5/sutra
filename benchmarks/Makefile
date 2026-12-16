# make -C benchmarks all   -> RESULTS.md (about 15 min; needs docker compose and hey)
# make -C benchmarks clean -> remove the containers and volumes
all:
	python3 bench.py > RESULTS.md.tmp && mv RESULTS.md.tmp RESULTS.md

clean:
	docker compose down -v

.PHONY: all clean
