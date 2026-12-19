cmake_minimum_required(VERSION 3.16)
project(myServer LANGUAGES CXX)

find_package(Threads REQUIRED)
find_package(ZLIB 1.2.9 REQUIRED) # uncompress2

add_library(WorldCore STATIC
	src/Concurrency/ThreadPool.cpp
	src/World/BlockUpdateDispatcher.cpp
	src/World/BlockUpdateSubscription.cpp
	src/World/ChunkData.cpp
	src/World/ChunkManager.cpp
	src/World/FlatWorld.cpp
	src/World/Simulator/SandSimulator.cpp
	src/World/Simulator/SimulatorManager.cpp
	src/World/Storage/ChunkStorage.cpp
	src/World/Storage/ChunkSaveQueue.cpp
	src/World/World.cpp
)
target_compile_features(WorldCore PUBLIC cxx_std_20)
target_link_libraries(WorldCore PUBLIC Threads::Threads)

add_executable(WorldBenchmark benchmarks/WorldBenchmark.cpp)
target_include_directories(WorldBenchmark PRIVATE src)
target_link_libraries(WorldBenchmark PRIVATE WorldCore)
target_compile_definitions(WorldBenchmark PRIVATE BENCHMARK_CONFIG="$<CONFIG>")

add_library(PlayCore STATIC
	src/Game/BlockInteraction.cpp
	src/Game/GameLoop.cpp
	src/Game/ServerMetrics.cpp
	src/Game/PlayerStateStorage.cpp
	src/Game/PlayerRegistry.cpp
	src/Session/ChunkBatchScheduler.cpp
	src/Protocol/ChunkDataSerializer.cpp
	src/Session/ChunkView.cpp
	src/Protocol/CreativeInventoryDecoder.cpp
	src/Protocol/PacketReader.cpp
	src/Protocol/PacketWriter.cpp
	src/Protocol/PlayPacketEncoder.cpp
	src/Session/PlayOutbox.cpp
	src/Session/PlaySession.cpp
	src/Session/PlayerReplication.cpp
	src/Session/SessionPackets.cpp
	src/Protocol/PlayerActionDecoder.cpp
	src/Protocol/PlayerEntityEncoder.cpp
	src/Protocol/PlayerMovementDecoder.cpp
)
target_link_libraries(PlayCore PUBLIC WorldCore ZLIB::ZLIB)

add_executable(myServer
	src/main.cpp
	src/Session/ConfigurationData.cpp
	src/Session/Connection.cpp
	src/Server.cpp
)
target_compile_features(myServer PRIVATE cxx_std_20)
target_link_libraries(myServer PRIVATE PlayCore)

configure_file(favicon.png favicon.png COPYONLY)
if(EXISTS "${PROJECT_SOURCE_DIR}/data/registry-774.snapshot")
	file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/data")
	configure_file(data/registry-774.snapshot data/registry-774.snapshot COPYONLY)
endif()

include(CTest)
if(BUILD_TESTING)
	add_executable(AsyncPlayTests tests/AsyncPlayTests.cpp)
	target_include_directories(AsyncPlayTests PRIVATE src)
	target_link_libraries(AsyncPlayTests PRIVATE PlayCore)
	add_test(NAME AsyncPlayTests COMMAND AsyncPlayTests)
	set_tests_properties(AsyncPlayTests PROPERTIES TIMEOUT 15 ENVIRONMENT "MYSERVER_CHUNK_BATCH_MS=150")
	add_executable(ChunkLoadingTests tests/ChunkLoadingTests.cpp)
	target_include_directories(ChunkLoadingTests PRIVATE src)
	target_link_libraries(ChunkLoadingTests PRIVATE WorldCore)
	add_test(NAME ChunkLoadingTests COMMAND ChunkLoadingTests)
	set_tests_properties(ChunkLoadingTests PROPERTIES TIMEOUT 20)
	add_executable(AsyncStorageTests tests/AsyncStorageTests.cpp)
	target_include_directories(AsyncStorageTests PRIVATE src)
	target_link_libraries(AsyncStorageTests PRIVATE WorldCore)
	add_test(NAME AsyncStorageTests COMMAND AsyncStorageTests)
	set_tests_properties(AsyncStorageTests PROPERTIES TIMEOUT 20)
	add_test(NAME WorldBenchmarkSmoke COMMAND WorldBenchmark --writes 65 --sand 257 --chunks 16)
	set_tests_properties(WorldBenchmarkSmoke PROPERTIES TIMEOUT 60)
	find_package(Python3 COMPONENTS Interpreter REQUIRED)
	add_executable(WorldTests tests/WorldTests.cpp)
	target_compile_features(WorldTests PRIVATE cxx_std_20)
	target_include_directories(WorldTests PRIVATE src)
	target_link_libraries(WorldTests PRIVATE PlayCore)
	add_test(NAME WorldTests COMMAND WorldTests)
	add_executable(CreativeInventoryDecoderTests
		tests/CreativeInventoryDecoderTests.cpp
		src/Protocol/CreativeInventoryDecoder.cpp
	)
	target_compile_features(CreativeInventoryDecoderTests PRIVATE cxx_std_20)
	target_include_directories(CreativeInventoryDecoderTests PRIVATE src)
	add_test(NAME CreativeInventoryDecoderTests COMMAND CreativeInventoryDecoderTests)
	add_executable(ChunkDataSerializerTests
		tests/ChunkDataSerializerTests.cpp
		src/Protocol/ChunkDataSerializer.cpp
	)
	target_link_libraries(ChunkDataSerializerTests PRIVATE WorldCore)
	target_compile_features(ChunkDataSerializerTests PRIVATE cxx_std_20)
	target_include_directories(ChunkDataSerializerTests PRIVATE src)
	add_test(NAME ChunkDataSerializerTests COMMAND ChunkDataSerializerTests)
	add_executable(PlayOutputTests
		tests/PlayOutputTests.cpp
		src/Protocol/PacketReader.cpp
		src/Protocol/PacketWriter.cpp
		src/Session/ChunkBatchScheduler.cpp
		src/Session/PlayOutbox.cpp
	)
	target_compile_features(PlayOutputTests PRIVATE cxx_std_20)
	target_include_directories(PlayOutputTests PRIVATE src)
	target_link_libraries(PlayOutputTests PRIVATE ZLIB::ZLIB)
	add_test(NAME PlayOutputTests COMMAND PlayOutputTests)
	add_test(
		NAME ProtocolIntegrationTests
		COMMAND
			${Python3_EXECUTABLE}
			${PROJECT_SOURCE_DIR}/tests/ProtocolIntegrationTests.py
			$<TARGET_FILE:myServer>
			${CMAKE_CURRENT_BINARY_DIR}
	)
endif()
