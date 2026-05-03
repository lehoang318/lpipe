# Local IPC
* underlying mechanism: shared memory
* process to process communication
* concepts
  + two processes communicate with each other via a number of various interfaces
  + via each interface, a number of data units/records could be communicated
  + data units of each interface have the same data structure
  + for each interface, structure/schema of data units contains two parts
    - user-defined: a struct of primitive attributes. nested structure is not supported. supported attribute types: uint8, uint32, int32, float32, bytes (an array of uint8)
    - internal framework: synchronization object, tx timestamp (ns) and record counter (0-255). record counter shall be automatically increased each time sender writes a new data unit. receiver shall check the record counter of consecutive records to evaluate the integrity of the data.
  + for each interface, the schema and maximum number of data units are configured via a json file.
  + all communication between two processes (all defined interfaces) take place in a shared memory area. the library shall abstract all details of shared memory initialization, synchronization & finalization.
  + the size of the shared memory area is automatically calculated from the defined interfaces
  + configuration: a json file in which all interfaces are defined
  + to initialize the library, a process needs to claim whether it is a sender or a receiver for each interface
  + the memory area for each interface shall acts as a circular buffer
    + Each time a sender writes a record, it shall write into the next slot in the reserved memory area
    + Before a receiver reads a record, it shall check whether the next record has new data or not

* Building blocks
  + common block
  + template block for code generation from interfaces' definitions
  + python scripts for code generating from interfaces' definitions
  + cmake build system

* compiler: gcc
* language: c++ 17
* build system: cmake (3.25+)
* python: 3.10+

* workflow
  + user creates a json file which defines information about all interfaces shall be used in communication
  + python script shall be used to validate the json file. examples of invalid cases
    - empty structure
    - unsupported data types
    - invalid number of records in an interface definition
  + python script shall be used to generate source files from the json files
  + the generated headers shall be included in application source code for communicating

* key quality metrics
  + speed
  + avoid external dependencies
