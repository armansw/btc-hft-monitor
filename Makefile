core: core.cpp engine.hpp
	g++ -O3 -Wall -Wextra -std=c++20 -pthread $< -o $@
test: core
	python3 test.py
live: monitor
	./monitor
legacy: core
	node feeds.mjs | ./core --live
evaluate: evaluate.cpp engine.hpp
	g++ -O3 -Wall -Wextra -std=c++20 $< -o $@
check: test evaluate risk features maker
	python3 test_maker.py
	python3 test_ledger.py
	python3 test_sandbox.py
	python3 test_flow.py
	./risk
	./evaluate < sample.txt
monitor: monitor.cpp engine.hpp
	g++ $(CPPFLAGS) -std=c++20 -pthread -O2 -Wall -Wextra $< -o $@ -lssl -lcrypto
risk: risk.cpp engine.hpp
	g++ -std=c++20 -Wall -Wextra $< -o $@
.PHONY: test check live legacy
features: features.cpp flow.hpp engine.hpp
	g++ -std=c++20 -O3 -Wall -Wextra $< -o $@
research: features
	python3 study.py
maker: maker.cpp
	g++ -std=c++20 -O3 -Wall -Wextra $< -o $@
