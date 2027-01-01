/*-----------------------------------------------------------------------------
 *
 * ofxSuperCollider: a SuperCollider control addon for openFrameworks.
 *
 * Copyright (c) 2009 Daniel Jones.
 *
 *	 <http://www.erase.net/>
 *
 * Distributed under the MIT License.
 * For more information, see ofxSuperCollider.h.
 *
 *---------------------------------------------------------------------------*/

#include "ofxSCNode.h"
#include "ofxSCGroup.h"

int ofxSCNode::id_base = 2000;

ofxSCNode::ofxSCNode(ofxSCServer *_server)
{
	nodeID = 0;
	created = false;
    server = nullptr;
    setServer(_server);
}

ofxSCNode::~ofxSCNode()
{
    setServer(nullptr);
}

void ofxSCNode::addToHead(ofxSCGroup group)
{
	this->create(0, group.nodeID);
}

void ofxSCNode::addToTail(ofxSCGroup group)
{
	this->create(1, group.nodeID);
}

void ofxSCNode::run(bool b){
    const auto stateLock = ofxSCServer::lockState();
    ofxOscMessage m;
    m.setAddress("/n_run");
    m.addIntArg(nodeID);
    m.addIntArg(b ? 1 : 0);
    
    if(isCreated() || server->getBLatency()){
        server->sendMsg(m);
    }else{
        storedMessages.push_back(m);
    }
}

void ofxSCNode::ensureNodeID()
{
    if(nodeID != 0) return;
    const int previousID = nodeID;
    nodeID = id_base++;
    if(server != nullptr) server->reindexNode(this, previousID);
}

void ofxSCNode::free()
{
    const auto stateLock = ofxSCServer::lockState();
	ofxOscMessage m;
	m.setAddress("/n_free");
	m.addIntArg(nodeID);
	server->sendMsg(m);
	
//	created = false;
}

void ofxSCNode::create(int position, int groupID)
{
}

void ofxSCNode::order(int position, int groupID)
{
    const auto stateLock = ofxSCServer::lockState();
    ofxOscMessage m;
    
    m.setAddress("/n_order");
    m.addIntArg(position);
    m.addIntArg(groupID);
    m.addIntArg(nodeID);
    
    if(isCreated() || server->getBLatency()){
        server->sendMsg(m);
    }else{
        storedMessages.push_back(m);
    }
}

void ofxSCNode::order(int position, std::vector<int> groupIDs)
{
    const auto stateLock = ofxSCServer::lockState();
    ofxOscMessage m;
    
    m.setAddress("/n_order");
    m.addIntArg(position);
    for(int groupID : groupIDs) m.addIntArg(groupID);
    m.addIntArg(nodeID);
    
    if(isCreated() || server->getBLatency()){
        server->sendMsg(m);
    }else{
        storedMessages.push_back(m);
    }
}

void ofxSCNode::moveBefore(int _nodeID){
    const auto stateLock = ofxSCServer::lockState();
    // No node to go before (it has no synth): "/n_before x -1" only fails
    if(_nodeID < 0) return;
    
    ofxOscMessage m;
    
    m.setAddress("/n_before");
    m.addIntArg(nodeID);
    m.addIntArg(_nodeID);
    
    if(isCreated() || server->getBLatency()){
        server->sendMsg(m);
    }else{
        storedMessages.push_back(m);
    }
}

void ofxSCNode::moveAfter(int _nodeID){
    const auto stateLock = ofxSCServer::lockState();
    ofxOscMessage m;
    
    m.setAddress("/n_after");
    m.addIntArg(nodeID);
    m.addIntArg(_nodeID);
    
    if(isCreated() || server->getBLatency()){
        server->sendMsg(m);
    }else{
        storedMessages.push_back(m);
    }
}

void ofxSCNode::markPending(){
    pendingSince = ofGetElapsedTimef();
    lastQuery = -1.0;
    queries = 0;
}

void ofxSCNode::checkPending(double now){
    if(created || ended || pendingSince < 0 || server == nullptr || nodeID <= 0) return;   // (-1: a grain, no notifications)
    if(now - pendingSince < 1.0) return;              // a normal /n_go comes well before
    if(queries >= 20){ pendingSince = -1.0; return; } // it never existed: stop asking
    if(lastQuery >= 0 && now - lastQuery < 0.5) return;
    lastQuery = now;
    queries++;
    ofxOscMessage m;
    m.setAddress("/n_query");
    m.addIntArg(nodeID);
    server->sendMsg(m);
}

void ofxSCNode::feedbackListener(ofxOscMessage &msg){
    // (the lock only where stored messages and arguments go out: a listener of
    // newFeedbackMessage runs the patch, which may wait on the audio thread)
    // the server says the node exists (a query's reply) while its /n_go never
    // arrived: the same as the /n_go
    if(msg.getAddress() == "/n_info" && !created && !ended && pendingSince >= 0){
        const auto stateLock = ofxSCServer::lockState();
        ofLogNotice("ofxSCNode") << "node " << nodeID << ": /n_go was lost, recovered by /n_query";
        pendingSince = -1.0;
        created = true;
        for(auto &m : storedMessages) server->sendMsg(m);
        storedMessages.clear();
        resendStoredArgs();
        return;
    }
    if(msg.getAddress() == "/n_go" || msg.getAddress() == "/n_end") pendingSince = -1.0;
    if(msg.getAddress() == "/n_go"){
        const auto stateLock = ofxSCServer::lockState();
        created = true;
        ended = false;
        for(auto &m : storedMessages) server->sendMsg(m);
        storedMessages.clear();
        resendStoredArgs();
    }else if(msg.getAddress() == "/n_end"){
        created = false;
        creationRequested = false;
        ended = true;
    }else if(msg.getAddress() == "/n_off"){
        
    }else if(msg.getAddress() == "/n_on"){
        
    }else if(msg.getAddress() == "/n_move"){
        
    }else if(msg.getAddress() == "/n_info"){
        
	}else if(msg.getAddress() == "/tr"){
		
    }else{
        newFeedbackMessage.notify(msg);
    }
}

void ofxSCNode::setServer(ofxSCServer *_server){
    if(server != nullptr)
        server->removeNodeListener(this);

    server = _server;
    if(server != nullptr)
        server->addNodeListener(this);
}

ofxSCServer* ofxSCNode::getServer(){
    return server;
}

bool ofxSCNode::capturingNRT() const {
    return server != nullptr && server->isNRTCapturing();
}
